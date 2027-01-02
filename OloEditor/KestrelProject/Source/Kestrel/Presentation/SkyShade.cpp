#include "OloEnginePCH.h"

#include "Kestrel/Presentation/SkyShade.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"

#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Scene/Scene.h"

namespace Kestrel::SkyShade
{
    using namespace OloEngine;

    namespace
    {
        // A house goes on under the snow, so that on a slope no light comes through beneath it.
        constexpr f32 kUnderGround = 1.5f;
        constexpr glm::vec3 kPerson{ 0.27f, 0.86f, 0.24f }; // half of somebody in winter clothes
        constexpr f32 kPersonDensity = 0.9f;

        glm::vec2 AxisOf(const glm::mat4& frame)
        {
            const glm::vec2 axis(frame[0].x, frame[0].z);
            return glm::dot(axis, axis) > 1e-6f ? glm::normalize(axis) : glm::vec2(1.0f, 0.0f);
        }

        // AmbientOccluder::Key. Which of two things has it does not matter, that it stays the same does.
        u32 KeyOf(u64 id)
        {
            return static_cast<u32>(id ^ (id >> 32u));
        }
    } // namespace

    AmbientOccluder Tower(const glm::mat4& frame, f32 half, f32 height)
    {
        half = std::max(half, 0.1f);
        height = std::max(height, 0.5f);
        return { glm::vec3(frame * glm::vec4(0.0f, 0.5f * height, 0.0f, 1.0f)), { half, 0.5f * height, half }, AxisOf(frame), std::clamp(0.9f / half, 0.6f, 0.9f) };
    }

    AmbientOccluder Station(const glm::mat4& frame, const BoundingBox& bounds)
    {
        const glm::vec3 low(bounds.Min.x, -kUnderGround, bounds.Min.z);
        const glm::vec3 half = glm::max(0.5f * (bounds.Max - low), glm::vec3(0.1f));
        return { glm::vec3(frame * glm::vec4(0.5f * (bounds.Max + low), 1.0f)), { half.x, half.y, half.z }, AxisOf(frame), 0.85f };
    }

    AmbientOccluder Person(const glm::mat4& member)
    {
        return { glm::vec3(member[3]) + glm::vec3(0.0f, kPerson.y, 0.0f), kPerson, AxisOf(member), kPersonDensity };
    }

    TArray<AmbientOccluder> Collect(const Scene& scene, const LiftVisuals::World& lifts, std::span<const std::span<const InstanceData>> members)
    {
        TArray<AmbientOccluder> all;
        const auto* site = Construction::Find(scene);
        i32 most = site ? site->Records.Num() : 0;
        for (const auto& [record, line] : lifts.Lines)
            most += line.Hides.Num();
        for (const auto& body : members)
            most += static_cast<i32>(body.size());
        all.Reserve(most);
        if (site)
        {
            for (const auto& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                glm::vec3 half = 0.5f * record.Size;
                half.y += 0.5f * kUnderGround;
                // Turned as the house is drawn: TargetHeight is a building's heading.
                const glm::vec2 axis(std::cos(record.TargetHeight), -std::sin(record.TargetHeight));
                all.Add({ scene.AbsoluteToRebased(record.Center) - glm::vec3(0.0f, 0.5f * kUnderGround, 0.0f), half, axis, 1.0f, KeyOf(record.Id) });
            }
        }
        for (const auto& [record, line] : lifts.Lines)
        {
            for (i32 i = 0; i < line.Hides.Num(); ++i)
            {
                const auto& box = line.Hides[i];
                auto& added = all.Add_GetRef(box);
                added.Key = KeyOf(record) * 64u + static_cast<u32>(i) + 1u;
                added.Center = scene.AbsoluteToRebased(box.Center);
            }
        }
        for (const auto& body : members)
        {
            for (const auto& member : body)
                all.Add_GetRef(Person(member.Transform)).Key = KeyOf(member.StableID);
        }
        return all;
    }

    void Present(Scene& scene, const LiftVisuals::World& lifts, std::span<const std::span<const InstanceData>> members)
    {
        if (TimeOfDaySystem::ClosedSky(scene) > 0.0f)
            scene.SetAmbientOccluders(Collect(scene, lifts, members));
        else if (!scene.GetAmbientOccluders().IsEmpty())
            scene.SetAmbientOccluders({});
    }
} // namespace Kestrel::SkyShade
