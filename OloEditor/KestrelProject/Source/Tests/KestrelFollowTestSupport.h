#pragma once

// A resort with a rope tow, a chairlift, a piste each and a restaurant on a busy morning, and the
// frame of a running game with the camera that follows somebody in it (issue #2370).

#include "KestrelOpeningResort.h"

#include "Kestrel/Presentation/FollowCamera.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Research/KestrelResearchComponent.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <stdexcept>

namespace Kestrel::Tests
{
    inline constexpr f32 kFollowFrame = 1.0f / 60.0f;

    struct FollowResort : OpeningResort
    {
        u64 Chair = 0;              // construction record
        bool LoadsModels = false; // people are drawn in pictures; before the first frame

        // `running`: with the game's scripts and its interface.
        explicit FollowResort(bool running = false) : OpeningResort(OfferedWinters(1).front(), 1, 40'000'000, running), m_Running(running)
        {
            Research::Ensure(*Valley).Researched.Add({ OloEngine::FString("kestrel.tech.chairlift"), 0, 0 });
            ++Research::Ensure(*Valley).Revision;
            BuildSecondLift("kestrel.lift.single_chair", 3.0f);
            Chair = Tows.back();
            Apply(Construction::kTest, Construction::ObjectCommand{ Chair });
            AdvanceTo(Clock::Now(*Valley) + Construction::Find(*Valley)->TestDurationSeconds);
            Apply(Construction::kOpen, Construction::ObjectCommand{ Chair });
            Apply(Construction::kOpen, Construction::ObjectCommand{ Runs.back() });
            OpenRestaurant();
            AdvanceToFirstOpenDay();
            AdvanceTo(Clock::Now(*Valley) + 80 * 60);
            // The player's camera reads the ground.
            if (!running)
                Valley->OnPhysics3DStart();
            Valley->OnViewportResize(1'920, 1'080);
            LookAtTheBase();
        }
        ~FollowResort()
        {
            FollowCamera::Cut(*Valley);
            if (m_Running)
                Valley->OnRuntimeStop();
            else
                Valley->OnPhysics3DStop();
        }
        FollowResort(const FollowResort&) = delete;
        FollowResort& operator=(const FollowResort&) = delete;

        // The player's camera, a strategy distance from the bottom station.
        void LookAtTheBase()
        {
            using namespace OloEngine;
            const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            const glm::vec3 at(base.x, Construction::GroundHeight(*Valley, base).value_or(0.0f), base.y);
            const StrategyCameraSettings limits{ { -4'990.0f, -4'990.0f }, { 4'990.0f, 4'990.0f } };
            if (!StrategyCameraDriver::LookFrom(*Valley, Valley->GetPrimaryCameraEntity().GetUUID(), limits, Valley->AbsoluteToRebased(at), 0.3f, 0.9f, 260.0f))
                throw std::runtime_error("the scene has no strategy camera");
        }

        [[nodiscard]] OloEngine::StrategyCameraDriver& Camera()
        {
            return *OloEngine::StrategyCameraDriver::Find(*Valley);
        }

        // Everybody wants lunch now, and goes for it from the next station on.
        void MakeHungry()
        {
            for (auto& guest : Guests::Ensure(*Valley).Present)
            {
                guest.Day.Hunger = std::max(guest.Day.Hunger, Guests::Tuning::kLunch);
                guest.Budget = std::max<i64>(guest.Budget, Guests::Tuning::kMealPrice);
            }
        }

        void SetSpeed(u32 speed)
        {
            Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
        }

        // One displayed frame as the game has it: the step, the player's camera, everybody in place, the view.
        void Frame(f32 seconds = kFollowFrame)
        {
            Valley->OnUpdateRuntime(OloEngine::Timestep{ seconds });
            GuestCrowd::Present(*Valley, seconds, LoadsModels);
            FollowCamera::PresentFrame(*Valley, seconds);
        }

      private:
        bool m_Running = false;
    };

    inline const OloEngine::InstanceData* DrawnMember(const OloEngine::Scene& scene, u64 id)
    {
        for (const auto& body : GuestCrowd::Members(scene))
            for (const auto& member : body)
                if (member.StableID == id)
                    return &member;
        return nullptr;
    }

    // The first guest drawn whose record is as asked.
    inline std::optional<FollowCamera::Target> FindDrawnGuest(const OloEngine::Scene& scene, const std::function<bool(const Guests::Guest&)>& wanted)
    {
        for (const auto& body : GuestCrowd::Members(scene))
        {
            for (const auto& member : body)
            {
                if (member.StableID >= GuestCrowd::kAttendantIds)
                    continue;
                const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | member.StableID);
                if (guest && wanted(*guest))
                    return FollowCamera::Target{ FollowCamera::Kind::Person, 0, member.StableID };
            }
        }
        return std::nullopt;
    }

    // Rides up, and which carrier: null while it does not.
    inline const LiftVisuals::RiderPose* RideOf(const OloEngine::Scene& scene, const FollowCamera::Target& guest)
    {
        const auto* lifts = GuestCrowd::LiftFrame(scene);
        if (!lifts)
            return nullptr;
        const auto rider = lifts->Riders.find(Lifts::kGuestRiderBit | guest.Id);
        return rider != lifts->Riders.end() && rider->second.Grip >= 0 ? &rider->second : nullptr;
    }
} // namespace Kestrel::Tests
