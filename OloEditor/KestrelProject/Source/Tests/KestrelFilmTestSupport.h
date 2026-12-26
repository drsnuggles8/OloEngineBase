#pragma once

// What the opt-in films of KestrelStart.olo's valley share (KestrelLiftFilmTest.cpp, KestrelRunFilmTest.cpp):
// a new game in winter with money and research, a lift built as the player builds it, a queue of guests,
// and a frame saved as a JPEG.

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace Kestrel::Tests::Film
{
    using namespace OloEngine;
    using namespace ConstructionFixture;

    inline constexpr u64 kDay = 24 * 3600;
    inline constexpr int kWarmupFrames = 180; // the streamed trees, the snow and the exposure settle

    // Half the size, as a JPEG: a film has thousands of frames.
    inline void SaveFrame(const std::filesystem::path& file, const std::vector<u8>& pixels)
    {
        constexpr u32 width = kCaptureWidth / 2;
        constexpr u32 height = kCaptureHeight / 2;
        std::vector<u8> half(static_cast<sizet>(width) * height * 3);
        for (u32 y = 0; y < height; ++y)
        {
            for (u32 x = 0; x < width; ++x)
            {
                for (u32 channel = 0; channel < 3; ++channel)
                {
                    const auto at = [&](u32 px, u32 py)
                    { return static_cast<u32>(pixels[(static_cast<sizet>(py) * kCaptureWidth + px) * 4 + channel]); };
                    const u32 sum = at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1);
                    half[(static_cast<sizet>(y) * width + x) * 3 + channel] = static_cast<u8>(sum / 4);
                }
            }
        }
        ASSERT_NE(stbi_write_jpg(file.string().c_str(), width, height, 3, half.data(), 88), 0) << file;
    }

    // A new game in January 1960 without its HUD, the clock at its first morning, every lift type researched.
    inline void OpenValley(Ref<Scene>& scene)
    {
        scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
        ASSERT_NE(sites.begin(), sites.end());
        sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 30'000'000;
        scene->PinGameContent();
        auto& start = Clock::Ensure(*scene);
        start.StartYear = 1960;
        start.StartMonth = 1;
        start.StartDay = 6;
        scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
        {
            const auto* definition = content->Database->Find(tech);
            ASSERT_NE(definition, nullptr) << tech;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Research::kResearchCommand,
                                          Research::ResearchCommand{ ContentRef::FromId(tech), definition->GetInteger("ResearchCost").value() }));
        }
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kMorning, 0));
    }

    // From now to that hour of day `day`, with fresh snow in the valley: it snows all day two days before, and
    // after that it is cold and clear.
    inline void AdvanceToAWinterDay(Scene& scene, u64 day, u64 hour)
    {
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, (day - 2) * kDay, 0));
        for (const u64 before : { 2ull, 1ull, 0ull })
        {
            auto* weather = Weather::Find(scene);
            ASSERT_NE(weather, nullptr);
            auto& today = weather->Today;
            const bool snowing = before == 2;
            today.Station.TemperatureC = -6.0f;
            today.Summit.TemperatureC = -12.0f;
            for (auto* sky : { &today.Station, &today.Summit })
            {
                sky->PrecipitationMm = snowing ? 30.0f : 0.0f; // of water: about 30 cm of snow
                sky->CloudFraction = snowing ? 0.95f : 0.05f;
                sky->WindMetresPerSecond = 2.0f;
            }
            today.PrecipitationStartHour = 0;
            today.PrecipitationHours = snowing ? 24 : 1;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, before == 0 ? day * kDay + hour * 3600 : (day - before + 1) * kDay, 0));
        }
    }

    // Built as the player builds it, with the operator the lift hires, tested and opened, and then eleven
    // o'clock on a winter morning. `line` is priced by Shaped.
    inline void OpenLift(Scene& scene, Construction::PlacementCommand line, u64& record)
    {
        const auto quote = C::QuotePlacement(scene, line);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        line.Uses = quote.Required;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, LiftTool::kBuildCommand, line));
        record = C::Find(scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kTest, C::ObjectCommand{ record }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, Clock::Now(scene) + C::Find(scene)->TestDurationSeconds, 0));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ record }));
        ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(scene, 55, 11));
        for (int i = 0; i < 12; ++i)
            scene.OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace
    }

    // `count` guests in the queue of the only lift, waiting since a while, the skills in turn, and the
    // clock `seconds` later. Then the watch speed as the player picks it (#2182), paused.
    inline void FillLift(Scene& scene, const LiftTool::Built& built, u32 count, std::span<const u16> skills, u64 seconds)
    {
        const u64 now = Clock::Now(scene);
        ASSERT_EQ(Lifts::Find(scene)->Operated.Num(), 1);
        const u64 segment = Lifts::Find(scene)->Operated[0].Id;
        auto& guests = Guests::Ensure(scene);
        guests.Present.Reset();
        guests.Active = {};
        guests.MoodSum = 0;
        for (u32 i = 0; i < count; ++i)
        {
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | (i + 1);
            guest.Act = Guests::Activity::WithLift;
            guest.Home = built.Bottom;
            guest.Where = segment;
            guest.Since = now - 600;
            guest.StaminaSeconds = 3'600;
            guest.Mood = 1'000;
            guest.Skill = skills[i % skills.size()];
            guest.Lateral = static_cast<i8>(static_cast<i32>(37 * i % 161) - 80);
            ASSERT_TRUE(Lifts::Join(scene, segment, guest.Id, Guests::LiftSkillOf(guest.Skill)));
            guests.MoodSum += guest.Mood;
            guests.Present.Add(guest);
        }
        guests.NextSerial = count + 1;
        guests.Active[static_cast<u32>(Guests::Activity::WithLift)] = count;
        ++guests.Revision;
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, now + seconds, 0));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
        ASSERT_TRUE(Clock::IsWatching(*Clock::Find(scene)));
    }

    // From here on every update renders, inside VisualCaptureDevice::Frame.
    inline void StartPicture(Scene& scene)
    {
        scene.SetGridVisible(false);
        scene.SetWorldAxisHelperVisible(false);
        scene.SetLightGizmosVisible(false);
        scene.SetIs3DModeEnabled(true);
        scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(scene);
        scene.SetRenderingEnabled(true);
    }

    // The lifts' symbols over the mountain belong to the HUD.
    inline void HideLiftSymbols(Scene& scene)
    {
        for (const auto& [id, cable] : GuestCrowd::LiftFrame(scene)->Lines)
        {
            if (auto entity = scene.TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol)))
            {
                entity->GetComponent<UIImageComponent>().m_IconName.clear();
                entity->GetComponent<UIImageComponent>().m_Color.a = 0.0f; // without an icon it is a square of that colour
                entity->GetComponent<UIPanelComponent>() = {};
                entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
            }
        }
    }

    // What the game shows in a frame, `seconds` after the last one: the snow, then everybody on it. The module's own
    // frame hook does the same in a host with an application or a fixed time (GameModuleHost::IsHostTimeFixed).
    inline void Show(Scene& scene, f32 seconds)
    {
        WinterLook::Present(scene, seconds);
        GuestCrowd::Present(scene, seconds, true);
        HideLiftSymbols(scene);
    }

    // From and to in absolute metres.
    inline void Aim(Scene& scene, Entity camera, const glm::vec3& eye, const glm::vec3& target)
    {
        auto& transform = camera.GetComponent<TransformComponent>();
        transform.Translation = scene.AbsoluteToRebased(eye);
        transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
    }
} // namespace Kestrel::Tests::Film
