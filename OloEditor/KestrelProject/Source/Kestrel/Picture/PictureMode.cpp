#include "OloEnginePCH.h"

#include "Kestrel/Picture/PictureMode.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Presentation/FollowCamera.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/PngWriter.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/GroundMark.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace Kestrel::Picture
{
    using namespace OloEngine;

    namespace
    {
        // The mode that shows a scene now: the frame hook is a plain function.
        Mode* s_Active = nullptr;

        // What the game puts on the mountain to work with, by the names it gives them: the map
        // overlay, what the piste tool draws on the ground (TrailDrawing.cs) and the build tools'
        // boxes (LiftTool.cs, StrategyBuildMode.cs, PadOutline.cs, SignTool.cs). The marks and signs
        // of built pistes are the mountain's and stay, unless the player turns "Piste lines" off.
        const std::array<std::string_view, 6> kNotInThePicture{ kTerrainOverlayEntityName, kScriptGroundMarkName, "Lift preview", "Placement preview",
                                                                "Level ground preview", "Sign in hand" };

        // Someone further away than this is gone to, not looked at from afar.
        constexpr f32 kNearSubject = 40.0f;
        constexpr f32 kSubjectDistance = 12.0f;
        // A turn starts and a followed subject is watched without a jerk.
        constexpr f32 kTurnEaseSeconds = 2.0f;

        struct WeatherLook
        {
            const char* Label;
            WeatherStateId State;
            f32 CloudCoverage;
            f32 SunDimming;
            f32 Precipitation;
        };
        // In the order of Weather. The sky's look per state is the scene's own (its presets).
        constexpr std::array<WeatherLook, static_cast<sizet>(Weather::Count)> kWeather{ {
            { "As it is", WeatherStateId::Clear, 0.0f, 0.0f, 0.0f },
            { "Clear", WeatherStateId::Clear, 0.08f, 0.0f, 0.0f },
            { "Overcast", WeatherStateId::Overcast, 0.85f, 0.5f, 0.0f },
            { "Snowfall", WeatherStateId::Snow, 0.9f, 0.5f, 0.75f },
            { "Rain", WeatherStateId::Rain, 0.9f, 0.55f, 0.6f },
            { "Storm", WeatherStateId::Storm, 0.97f, 0.8f, 1.0f },
            { "Fog", WeatherStateId::FogBank, 0.55f, 0.35f, 0.0f },
        } };

        [[nodiscard]] std::optional<f32> SunHour(const Scene& scene)
        {
            for (const auto suns = scene.GetAllEntitiesWith<TimeOfDayComponent>(); const auto entity : suns)
            {
                if (const auto& sun = suns.get<TimeOfDayComponent>(entity); sun.m_Enabled && std::isfinite(sun.m_TimeOfDayHours))
                    return sun.m_TimeOfDayHours;
            }
            return std::nullopt;
        }

        [[nodiscard]] Target SkierTarget(const Scene& scene, const InstanceData& member)
        {
            return { member.StableID, 0, scene.RebasedToAbsolute(glm::vec3(member.Transform[3])) + glm::vec3(0.0f, 1.0f, 0.0f) };
        }

        [[nodiscard]] Target ChairTarget(const LiftVisuals::Line& line, const i32 grip)
        {
            // The grip is on the rope; what hangs from it is about two metres lower.
            return { line.Lift, static_cast<u32>(grip), glm::vec3(line.Grips[grip][3]) - glm::vec3(0.0f, 2.0f, 0.0f) };
        }

        // The same one again this frame.
        [[nodiscard]] std::optional<Target> FindAgain(const Scene& scene, const Subject subject, const Target& before)
        {
            if (subject == Subject::Skier)
            {
                for (const auto& members : GuestCrowd::Members(scene))
                {
                    const auto found = std::ranges::lower_bound(members, before.Id, {}, &InstanceData::StableID);
                    if (found != members.end() && found->StableID == before.Id)
                        return SkierTarget(scene, *found);
                }
            }
            else if (const auto* lifts = subject == Subject::Chair ? GuestCrowd::LiftFrame(scene) : nullptr)
            {
                for (const auto& [record, line] : lifts->Lines)
                {
                    if (line.Lift == before.Id && before.Place < static_cast<u32>(line.Grips.Num()))
                        return ChairTarget(line, static_cast<i32>(before.Place));
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] const char* NobodyThere(const Subject subject)
        {
            switch (subject)
            {
                case Subject::Skier:
                    return "Nobody is on the slopes right now.";
                case Subject::Chair:
                    return "No lift has chairs or bars on its rope right now.";
                case Subject::Count:
                    break;
            }
            return "There is nothing to follow.";
        }
    } // namespace

    std::span<const std::string_view> WorkingMarks()
    {
        return kNotInThePicture;
    }

    const char* WeatherLabel(const Weather weather)
    {
        return weather < Weather::Count ? kWeather[static_cast<sizet>(weather)].Label : "";
    }

    const char* SubjectLabel(const Subject subject)
    {
        constexpr std::array<const char*, static_cast<sizet>(Subject::Count)> labels{ "Skier", "Chair or bar" };
        return subject < Subject::Count ? labels[static_cast<sizet>(subject)] : "";
    }

    TArray<Target> FindTargets(const Scene& scene, const Subject subject)
    {
        TArray<Target> targets;
        if (subject == Subject::Skier)
        {
            for (const auto& members : GuestCrowd::Members(scene))
            {
                for (const InstanceData& member : members)
                {
                    // The lifts' attendants are drawn with the guests and stand at their lift all day.
                    if (member.StableID < GuestCrowd::kAttendantIds || member.StableID >= GuestCrowd::kPatrolMember)
                        targets.Add(SkierTarget(scene, member));
                }
            }
        }
        else if (const auto* lifts = subject == Subject::Chair ? GuestCrowd::LiftFrame(scene) : nullptr)
        {
            for (const auto& [record, line] : lifts->Lines)
            {
                for (i32 grip = 0; grip < line.Grips.Num(); ++grip)
                    targets.Add(ChairTarget(line, grip));
            }
        }
        std::sort(targets.GetData(), targets.GetData() + targets.Num(), [](const Target& a, const Target& b)
                  { return a.Id != b.Id ? a.Id < b.Id : a.Place < b.Place; });
        return targets;
    }

    // ── In and out ──────────────────────────────────────────────────────────

    Mode::Mode() = default;

    Mode::~Mode()
    {
        SceneEnded();
        FinishWriting();
    }

    bool Mode::Enter(Scene& scene, Folders folders)
    {
        if (m_Scene || s_Active)
            return false;
        const Entity eye = scene.GetPrimaryCameraEntity();
        const auto* site = Construction::Find(scene);
        if (!eye || !eye.HasComponent<CameraComponent>() || !site || !site->Parcel)
            return false;
        // From where the player sees the mountain now.
        FollowCamera::Cut(scene);

        m_Scene = &scene;
        m_Held = Ref<Scene>(&scene);
        m_Folders = std::move(folders);
        // A flight over another mountain leads nowhere here.
        if (std::exchange(m_Map, site->Parcel) != site->Parcel)
            m_Flight.Reset();
        m_Followed = {};
        m_Message = {};
        m_WasPaused = scene.IsPaused();
        m_Running = false;
        m_SpeedChanged = false;
        m_Shot = Shot::None;
        // The light is this visit's; the sizes and times the player chose stay.
        m_Choices.Brightness = 0;
        m_Choices.OwnTime = false;
        m_Choices.Sky = Weather::AsItIs;
        m_Choices.QuarterHour = std::clamp(static_cast<i32>(std::lround(SunHour(scene).value_or(12.0f) * 4.0f)), 0, 95);

        m_Camera = PictureCamera([&scene](const f32 x, const f32 z) -> std::optional<f32>
                                 {
            const auto* land = Construction::Find(scene);
            return land ? Construction::ReadGroundHeight(scene, *land, { x, z }) : std::nullopt; },
                                 [&scene](const glm::dvec2 from, const glm::dvec2 to, TArray<f64>& metres)
                                 {
            if (const auto* land = Construction::Find(scene))
                (void)Construction::WithGroundHeights(scene, *land, Construction::TerrainRead::Preview, [&](const auto&, const auto& cells, const auto&)
                                                      { cells(from, to, metres); }); });
        const auto& lens = eye.GetComponent<CameraComponent>().Camera;
        const glm::mat4 world = scene.ComputeWorldTransform(eye);
        const glm::vec3 from = scene.RebasedToAbsolute(glm::vec3(world[3]));
        CameraPath::Point start;
        start.At = CameraPath::LookingAt(from, from - glm::vec3(world[2]) * 100.0f);
        start.FovDegrees = glm::degrees(lens.GetPerspectiveVerticalFOV());
        m_NearClip = lens.GetPerspectiveNearClip();
        m_FarClip = lens.GetPerspectiveFarClip();
        m_Camera.Place(start);

        if (std::exchange(m_UnwrittenFor, m_Folders.Places) != m_Folders.Places)
            m_UnwrittenEdits.Reset();
        u32 skipped = 0;
        (void)ReadPlacesFile(m_Places, skipped);
        if (skipped > 0)
        {
            OLO_WARN("[Picture] {} saved places could not be used and were left out", skipped);
            Say(std::format("{} of your saved places could not be used.", skipped), true);
        }
        // Saved in an earlier visit, and kept as promised until KESTREL closes.
        (void)ApplyEdits(m_Places, m_UnwrittenEdits);

        s_Active = this;
        scene.SetPaused(true);
        Show();
        OLO_INFO("[Picture] Picture mode on");
        return true;
    }

    void Mode::Leave()
    {
        if (!m_Scene)
            return;
        StopShot();
        m_Capture.End();
        m_Wanted = m_Taking = m_Release = false;
        RestoreSpeed();
        (void)m_Scene->SetPresentationOverride(std::nullopt);
        m_Scene->SetPaused(m_WasPaused);
        LetSceneGo();
        OLO_INFO("[Picture] Picture mode off");
    }

    void Mode::SceneEnded()
    {
        if (!m_Scene)
            return;
        m_Capture.End();
        m_Wanted = m_Taking = m_Release = false;
        m_Shot = Shot::None;
        LetSceneGo();
    }

    void Mode::LetSceneGo()
    {
        m_Camera = PictureCamera(); // it asks the scene for its ground
        m_Scene = nullptr;
        s_Active = nullptr;
        m_Held.Reset();
    }

    // ── A frame ─────────────────────────────────────────────────────────────

    ScenePresentationOverride Mode::Look() const
    {
        const auto& view = m_Camera.Get();
        ScenePresentationOverride look;
        look.Position = view.At.Position;
        look.Orientation = CameraPath::Orientation(view.At);
        look.VerticalFovRadians = glm::radians(view.FovDegrees);
        look.NearClip = m_NearClip;
        look.FarClip = m_FarClip;
        look.ExposureStops = static_cast<f32>(m_Choices.Brightness) / 3.0f;
        if (m_Choices.OwnTime)
            look.TimeOfDayHours = static_cast<f32>(std::clamp(m_Choices.QuarterHour, 0, 95)) * 0.25f;
        if (m_Choices.Sky != Weather::AsItIs && m_Choices.Sky < Weather::Count)
        {
            const auto& sky = kWeather[static_cast<sizet>(m_Choices.Sky)];
            look.Weather = PictureSky{ sky.State, sky.CloudCoverage, sky.SunDimming, sky.Precipitation };
        }
        if (m_Choices.Blur)
        {
            // Sharp at the focus, fully blurred at three fifths of its distance before or behind.
            look.DepthOfField = PictureBlur{ .FocusMetres = view.FocusMetres,
                                             .RangeMetres = std::max(0.5f, 0.6f * view.FocusMetres),
                                             .RadiusAt1080 = 2.4f * static_cast<f32>(std::clamp(m_Choices.BlurStrength, 1, 10)) };
        }
        look.HiddenEntities.Reserve(static_cast<i32>(kNotInThePicture.size()));
        for (const std::string_view name : kNotInThePicture)
            look.HiddenEntities.Add(FString(name));
        if (!m_Choices.PisteLines)
            look.HiddenEntities.Add(FString(PisteMarks::kMarkName));
        return look;
    }

    bool Mode::Show()
    {
        if (m_Scene->SetPresentationOverride(Look()))
            return true;
        OLO_ERROR("[Picture] The view could not be shown; the last one stays");
        return false;
    }

    void Mode::Update(const CameraInput& input, const f32 seconds)
    {
        PollWriting();
        if (!m_Scene || !std::isfinite(seconds) || seconds < 0.0f)
            return;
        if (m_Wanted)
            return;
        if (m_Taking)
        {
            if (m_Release)
                return;
            m_Capture.FrameDrawn();
            if (m_Capture.IsRunning())
                return;
            if (m_Capture.IsFinished())
                WriteFinishedPicture();
            else
                Say(std::format("No picture was taken: {}.", m_Capture.Failure().ToView()), true);
            m_Release = true;
            return;
        }

        const f32 moved = std::min(seconds, kLongestMove);
        m_ShotSeconds += seconds;
        switch (m_Shot)
        {
            case Shot::None:
            case Shot::Follow:
                m_Camera.Step(input, moved);
                break;
            case Shot::Turn:
            {
                const f32 rate = 360.0f / static_cast<f32>(std::clamp(m_Choices.TurnSeconds, 20, 180));
                const f32 begun = std::clamp((m_ShotSeconds - kHoldSeconds) / kTurnEaseSeconds, 0.0f, 1.0f);
                m_Camera.SetTurning((m_Choices.TurnLeft ? -rate : rate) * begun);
                m_Camera.Step(input, moved);
                // The turn itself is the film's, and takes the time the player set.
                m_Camera.Step({}, seconds - moved);
                break;
            }
            case Shot::Flight:
            {
                const f32 flight = static_cast<f32>(std::clamp(m_Choices.FlightSeconds, 5, 60));
                m_Camera.Put(m_Path.At((m_ShotSeconds - kHoldSeconds) / flight));
                if (m_ShotSeconds >= flight + 2.0f * kHoldSeconds)
                    StopShot();
                break;
            }
        }
        Show();
    }

    void Mode::PresentFrame(Scene& scene)
    {
        if (!s_Active || s_Active->m_Scene != &scene || s_Active->m_Shot != Shot::Follow || s_Active->IsTakingPicture())
            return;
        s_Active->FollowTarget();
        s_Active->Show();
    }

    void Mode::FollowTarget()
    {
        if (const auto now = FindAgain(*m_Scene, m_FollowedKind, m_Followed))
        {
            m_Followed = *now;
            m_Camera.MoveCentre(now->At);
            return;
        }
        StopShot();
        Say(m_FollowedKind == Subject::Skier ? "The skier went inside or home." : "The lift is gone.", false);
    }

    void Mode::Say(const std::string_view text, const bool caution)
    {
        m_Message = { FString(text), caution };
    }

    // ── The picture ─────────────────────────────────────────────────────────

    glm::uvec2 Mode::PictureSize() const
    {
        return m_Scene ? glm::uvec2(m_Scene->GetViewportWidth(), m_Scene->GetViewportHeight()) * std::clamp(m_Choices.Scale, 1u, 4u) : glm::uvec2(0u);
    }

    void Mode::TakePicture()
    {
        if (!m_Scene || IsTakingPicture())
            return;
        if (m_Folders.Pictures.empty())
        {
            Say("No picture was taken: this computer names no Pictures folder.", true);
            return;
        }
        // One at a time: a file's number comes from the files that are there.
        if (m_Writing)
        {
            Say("The last picture is still being saved. Try again in a moment.");
            return;
        }
        m_Message = {};
        m_Wanted = true;
    }

    void Mode::BetweenFrames()
    {
        if (std::exchange(m_Release, false))
        {
            m_Capture.End();
            m_Taking = false;
        }
        if (!std::exchange(m_Wanted, false) || !m_Scene)
            return;
        // The capture draws what the scene shows, and Update stopped publishing when the picture
        // was asked for: what the player set since the last frame belongs in it.
        if (!Show())
        {
            Say("No picture was taken: this view cannot be drawn. OloEngine.log says more.", true);
            return;
        }
        const glm::uvec2 size = PictureSize();
        std::string reason;
        m_Taking = m_Capture.Begin(*m_Scene, { .Width = size.x, .Height = size.y }, reason);
        if (!m_Taking)
        {
            OLO_ERROR("[Picture] No picture was taken: {}", reason);
            Say(std::format("No picture was taken: {}.", reason), true);
        }
    }

    void Mode::WriteFinishedPicture()
    {
        auto file = NextPictureFile(m_Folders.Pictures);
        m_Writing = std::make_shared<Writing>();
        m_Writing->Name = FString(file.filename().string());
        m_Writing->Reduced = m_Capture.WasReduced();
        Say(std::format("Saving {}...", m_Writing->Name.ToView()));
        m_WriteTask = Tasks::Launch(
            "KestrelPicture", [file = std::move(file), width = m_Capture.Tiles().Width, height = m_Capture.Tiles().Height, pixels = m_Capture.Take(), state = m_Writing]() mutable
            {
                // The reason names the file's whole path, which can hold the player's name: it
                // goes to the log, not to a screen that may be recorded.
                std::string reason;
                const bool written = WriteNewPicture(file, width, height, std::span<const u8>(pixels.GetData(), static_cast<sizet>(pixels.Num())), reason);
                // Read again only once Done says so.
                state->Name = FString(file.filename().string());
                if (!written)
                    OLO_ERROR("[Picture] {} could not be saved: {}", state->Name.ToView(), reason);
                state->Failed = !written;
                state->Done = true; },
            Tasks::ETaskPriority::BackgroundNormal);
    }

    void Mode::PollWriting()
    {
        if (!m_Writing || !m_Writing->Done)
            return;
        const auto written = std::exchange(m_Writing, nullptr);
        if (written->Failed)
            Say("The picture could not be saved. OloEngine.log says why.", true);
        else if (written->Reduced)
            Say(std::format("Saved {}. The graphics card is short of memory, so some effects are missing. A smaller picture or a lower graphics quality needs less.", written->Name.ToView()), true);
        else
        {
            Say(std::format("Saved {}", written->Name.ToView()));
            OLO_INFO("[Picture] Saved {}", written->Name.ToView());
        }
    }

    void Mode::FinishWriting()
    {
        if (m_WriteTask.IsValid())
            m_WriteTask.Wait();
        PollWriting();
    }

    void Mode::FocusOnMiddle()
    {
        if (!m_Scene)
            return;
        const auto& view = m_Camera.Get();
        const glm::vec3 way = CameraPath::Forward(view.At.YawDegrees, view.At.PitchDegrees);
        std::optional<f32> nearest = m_Camera.DistanceToGround(way);
        // Someone in the middle is meant, not the snow behind them.
        for (const Subject subject : { Subject::Skier, Subject::Chair })
        {
            for (const Target& target : FindTargets(*m_Scene, subject))
            {
                const glm::vec3 to = target.At - view.At.Position;
                const f32 along = glm::dot(to, way);
                if (along > 0.5f && glm::length(to - way * along) < std::max(1.0f, 0.02f * along) && (!nearest || along < *nearest))
                    nearest = along;
            }
        }
        if (nearest)
            m_Camera.SetFocus(*nearest);
        else
            // No distance is the sky's: a far focus would still blur the mountains before it.
            Say("The middle of the picture is the sky: nothing is blurred.");
        m_Choices.Blur = nearest.has_value();
    }

    // ── The film ────────────────────────────────────────────────────────────

    bool Mode::AddFlightPoint()
    {
        if (!m_Scene || m_Flight.Num() >= kMaxFlightPoints)
            return false;
        m_Flight.Add(m_Camera.Get());
        return true;
    }

    void Mode::RemoveFlightPoint()
    {
        if (!m_Flight.IsEmpty())
            m_Flight.Pop();
    }

    void Mode::ClearFlight()
    {
        m_Flight.Reset();
    }

    bool Mode::StartFlight()
    {
        if (!m_Scene || IsTakingPicture() || m_Flight.Num() < 2)
            return false;
        StopShot();
        const auto* land = Construction::Find(*m_Scene);
        if (!land)
            return false;
        // Under one read of the mountain: a long flight asks for many heights.
        const auto read = Construction::WithGroundHeights(*m_Scene, *land, Construction::TerrainRead::Preview, [this](const auto& heights, const auto& cells, const auto&)
                                                          { m_Path = CameraPath::Flight({ m_Flight.GetData(), static_cast<sizet>(m_Flight.Num()) }, [&heights](const f32 x, const f32 z)
                                                                                        { return heights({ x, z }); }, PictureCamera::kClearanceMetres, cells); });
        if (!read.Accepted)
        {
            OLO_ERROR("[Picture] No flight: the mountain cannot be read: {}", read.Reason);
            Say("The flight cannot start: the mountain's ground could not be read. OloEngine.log says more.", true);
            return false;
        }
        if (m_Path.IsEmpty())
            return false;
        m_BeforeShot = m_Camera.Get();
        m_Message = {};
        m_ShotSeconds = 0.0f;
        m_Shot = Shot::Flight;
        m_Camera.Release();
        m_Camera.Put(m_Path.At(0.0f));
        Show();
        // The camera jumps to the first place.
        Renderer3D::ResetFrameCamera();
        return true;
    }

    bool Mode::StartTurn()
    {
        if (!m_Scene || IsTakingPicture())
            return false;
        StopShot();
        const auto& view = m_Camera.Get();
        const glm::vec3 way = CameraPath::Forward(view.At.YawDegrees, view.At.PitchDegrees);
        const auto distance = m_Camera.DistanceToGround(way);
        if (!distance)
        {
            Say("Point the camera at the place to turn round: the middle of the picture is the sky.");
            return false;
        }
        m_Message = {};
        m_Camera.Hold(view.At.Position + way * *distance);
        m_ShotSeconds = 0.0f;
        m_Shot = Shot::Turn;
        Show();
        return true;
    }

    bool Mode::StartFollowing(const bool next)
    {
        if (!m_Scene || IsTakingPicture())
            return false;
        const Subject kind = m_Choices.Follow;
        const auto targets = FindTargets(*m_Scene, kind);
        if (targets.IsEmpty())
        {
            Say(NobodyThere(kind));
            return false;
        }
        const auto& view = m_Camera.Get();
        i32 chosen = 0;
        if (next && m_FollowedKind == kind && m_Followed.Id != 0)
        {
            // The first one after the last one followed, in the list's order.
            while (chosen < targets.Num() && (targets[chosen].Id < m_Followed.Id ||
                                              (targets[chosen].Id == m_Followed.Id && targets[chosen].Place <= m_Followed.Place)))
                ++chosen;
            chosen %= targets.Num();
        }
        else
        {
            // Near, and near the middle of the view: twenty times further off at a right angle.
            const glm::vec3 way = CameraPath::Forward(view.At.YawDegrees, view.At.PitchDegrees);
            f32 best = std::numeric_limits<f32>::max();
            for (i32 i = 0; i < targets.Num(); ++i)
            {
                const glm::vec3 to = targets[i].At - view.At.Position;
                const f32 distance = std::max(glm::length(to), 1.0e-3f);
                if (const f32 score = distance * (1.0f + 20.0f * (1.0f - glm::dot(to / distance, way))); score < best)
                {
                    best = score;
                    chosen = i;
                }
            }
        }
        StopShot();
        m_Followed = targets[chosen];
        m_FollowedKind = kind;
        m_Message = {};
        const bool distant = glm::distance(view.At.Position, m_Followed.At) > kNearSubject;
        m_Camera.Hold(m_Followed.At, distant ? kSubjectDistance : 0.0f);
        m_ShotSeconds = 0.0f;
        m_Shot = Shot::Follow;
        Show();
        if (distant)
            Renderer3D::ResetFrameCamera();
        return true;
    }

    void Mode::StopShot()
    {
        const Shot ended = std::exchange(m_Shot, Shot::None);
        if (ended == Shot::None)
            return;
        m_Camera.Release();
        if (ended == Shot::Flight)
        {
            // Back where the player was looking from.
            m_Camera.Put(m_BeforeShot);
            Renderer3D::ResetFrameCamera();
        }
        Show();
    }

    // ── Places ──────────────────────────────────────────────────────────────

    TArray<i32> Mode::PlacesOfThisMap() const
    {
        TArray<i32> here;
        for (i32 i = 0; i < m_Places.Num(); ++i)
        {
            if (m_Places[i].Map == m_Map)
                here.Add(i);
        }
        return here;
    }

    i32 Mode::PlaceCount() const
    {
        return PlacesOfThisMap().Num();
    }

    bool Mode::SavePlace()
    {
        if (!m_Scene)
            return false;
        return EditPlaces({ { m_Map, m_Camera.Get() } });
    }

    void Mode::GoToPlace(const i32 index)
    {
        const auto here = PlacesOfThisMap();
        if (!m_Scene || IsTakingPicture() || index < 0 || index >= here.Num())
            return;
        StopShot();
        m_Camera.Place(m_Places[here[index]].View);
        Show();
        Renderer3D::ResetFrameCamera();
    }

    void Mode::DeletePlace(const i32 index)
    {
        const auto here = PlacesOfThisMap();
        if (index < 0 || index >= here.Num())
            return;
        (void)EditPlaces({ m_Places[here[index]], /*Deleted=*/true });
    }

    bool Mode::ReadPlacesFile(TArray<SavedPlace>& out, u32& outSkipped)
    {
        out.Reset();
        outSkipped = 0;
        std::error_code error;
        if (m_Folders.Places.empty() || !std::filesystem::is_regular_file(m_Folders.Places, error))
            return false;
        if (ReadPlaces(FileSystem::ReadFileText(m_Folders.Places), out, outSkipped))
            return true;
        // Kept beside the new one, and beside an earlier one: saving a place must not wipe what a
        // person could repair.
        auto aside = m_Folders.Places;
        aside.replace_extension(".unreadable.json");
        for (u32 copy = 2; std::filesystem::exists(aside, error); ++copy)
            aside = m_Folders.Places.parent_path() / std::format("{}.unreadable-{}.json", m_Folders.Places.stem().string(), copy);
        std::filesystem::rename(m_Folders.Places, aside, error);
        OLO_ERROR("[Picture] The saved places could not be read; the file was {}", error ? "left as it is" : "set aside as *.unreadable.json");
        if (error)
            m_Folders.Places.clear(); // and nothing is written over it
        Say("Your saved places could not be read. OloEngine.log says more.", true);
        return false;
    }

    bool Mode::EditPlaces(const PlaceEdit& edit)
    {
        // Into the file as it is now: another KESTREL may have saved or deleted a place since this
        // one read it. Without a file, into what this one knows.
        TArray<SavedPlace> places;
        u32 skipped = 0;
        u32 leftOut = 0;
        if (ReadPlacesFile(places, skipped))
        {
            leftOut = ApplyEdits(places, m_UnwrittenEdits);
            m_Places = std::move(places);
        }
        if (ApplyEdits(m_Places, { edit }) > 0)
        {
            Say(std::format("{} places are saved already. Delete one first.", kMaxSavedPlaces), true);
            return false;
        }
        m_UnwrittenEdits.Add(edit);

        AtomicWriteOptions options;
        options.CreateParentDirectories = true;
        // The write logs why it failed.
        if (!m_Folders.Places.empty() && FileSystem::WriteFileAtomically(m_Folders.Places, WritePlaces(m_Places), options))
        {
            m_UnwrittenEdits.Reset();
            if (leftOut > 0)
                Say(std::format("{} places saved earlier found no room in the file and are gone.", leftOut), true);
        }
        else
            Say("Your places are kept only until you close KESTREL: their file could not be written.", true);
        return true;
    }

    // ── The mountain's speed ────────────────────────────────────────────────

    bool Mode::HasWeather() const
    {
        if (!m_Scene)
            return false;
        for (const auto directors = m_Scene->GetAllEntitiesWith<WeatherStateComponent>(); const auto entity : directors)
        {
            if (directors.get<WeatherStateComponent>(entity).m_Enabled)
                return true;
        }
        return false;
    }

    bool Mode::CanRun() const
    {
        const auto* clock = m_Scene ? Clock::Find(*m_Scene) : nullptr;
        return clock && !clock->Pacing.Advancing;
    }

    bool Mode::BorrowSpeed(const u32 speed) const
    {
        return m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ .Speed = speed, .StopMask = Clock::kSpeedStops, .Borrowed = 1 }).Accepted;
    }

    void Mode::SetRunning(const bool run)
    {
        if (!m_Scene || run == m_Running || IsTakingPicture() || (run && !CanRun()))
            return;
        if (run && !m_SpeedChanged)
        {
            const auto& pacing = Clock::Find(*m_Scene)->Pacing;
            m_SpeedBefore = pacing.Speed;
            m_StopBefore = pacing.LastStop;
            m_SpeedChanged = true;
            // The pace of life (#2182): people and lifts move as they would.
            if (!BorrowSpeed(Clock::kWatchSpeed))
                OLO_ERROR("[Picture] The watch speed was refused; the mountain runs at speed {}", m_SpeedBefore);
        }
        m_Running = run;
        m_Scene->SetPaused(!run);
    }

    void Mode::RestoreSpeed()
    {
        m_Running = false;
        if (!std::exchange(m_SpeedChanged, false))
            return;
        // The clock stopped by itself meanwhile (a month that could not be closed): it stands, and
        // the game says why. The old speed would run past that. A stop from before the picture is
        // no reason: the borrowed speed may not have reached the clock yet.
        if (const auto* clock = Clock::Find(*m_Scene); clock && clock->Pacing.Speed == 0 && clock->Pacing.LastStop.Reason != ClockStopReason::None && !(clock->Pacing.LastStop == m_StopBefore))
            return;
        if (!BorrowSpeed(m_SpeedBefore))
            OLO_ERROR("[Picture] The player's speed {} was refused; the mountain stays at the watch speed", m_SpeedBefore);
    }
} // namespace Kestrel::Picture
