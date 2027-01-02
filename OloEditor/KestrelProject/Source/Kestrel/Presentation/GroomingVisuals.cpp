#include "OloEnginePCH.h"

#include "Kestrel/Presentation/GroomingVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <string>
#include <string_view>

namespace Kestrel::GroomingVisuals
{
    // On a runtime-owned entity, as ResortSound's: never saved, digested or registered.
    struct MachineState
    {
        struct Batch
        {
            u64 Owner = 0;
            u32 Part = 0;
        };
        OloEngine::TArray<Batch> Batches;
    };
} // namespace Kestrel::GroomingVisuals

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::GroomingVisuals::MachineState>(Entity, Kestrel::GroomingVisuals::MachineState&)
    {
    }
} // namespace OloEngine

namespace Kestrel::GroomingVisuals
{
    using namespace OloEngine;

    namespace
    {
        enum Part : u32
        {
            Machine,
            Drag,
            RollerFrame,
            RollerDrum
        };
        struct Model
        {
            std::string_view Path;
            u64 Asset; // its registry handle
        };
        // The groomer as it looks after some hours of work.
        constexpr std::array<Model, 4> kModels = { {
            { "Models/Machines/Groomer/GroomerSnow.gltf", 5658746131264762374ull },
            { "Models/Machines/Groomer/GroomerDragSnow.gltf", 14405302675272509507ull },
            { "Models/Machines/SnowRoller/SnowRollerFrame.gltf", 12072528978550770877ull },
            { "Models/Machines/SnowRoller/SnowRollerDrum.gltf", 15279192808835341594ull },
        } };
        // Models/Machines/*/README.md.
        constexpr f32 kTracksReach = 1.2f; // of the groomer, ahead of its middle and behind it
        constexpr f32 kPin = 1.635f;
        constexpr f32 kRing = 1.795f;
        constexpr f32 kSinks = 0.03f;
        constexpr f32 kDragReach = 0.8f;
        constexpr f32 kCombs = 1.1f; // behind the middle of the drag: its rods
        constexpr f32 kDrumRadius = 0.52f;
        constexpr f32 kBar = 2.2f; // ahead of the drum: where the men walk, their hands' crossbar before them
        constexpr f32 kBeside = 0.48f;
        constexpr f32 kWide = 0.7f;
        constexpr f32 kStep = 0.3f;
        constexpr f32 kLane = 2.6f; // from one crew to the next beside it

        struct Line
        {
            TArray<glm::vec2> Points;
            TArray<f32> Along; // metres to each point
            f32 HalfWidth = 0.0f;

            [[nodiscard]] f32 Length() const
            {
                return Along.IsEmpty() ? 0.0f : Along.Last();
            }
            // The place `metres` down the line. Before its top and past its foot it goes straight on.
            [[nodiscard]] glm::vec2 At(f32 metres) const
            {
                i32 i = 1;
                while (i + 1 < Points.Num() && Along[i] < metres)
                    ++i;
                const f32 piece = std::max(Along[i] - Along[i - 1], 1e-3f);
                return Points[i - 1] + (Points[i] - Points[i - 1]) * ((metres - Along[i - 1]) / piece);
            }
            // Looked at over some metres, so that nobody turns on the spot where two sections meet.
            [[nodiscard]] glm::vec2 Heading(f32 metres) const
            {
                constexpr f32 kLook = 6.0f;
                const glm::vec2 way = At(metres + kLook) - At(metres - kLook);
                const f32 length = glm::length(way);
                return length > 1e-3f ? way / length : glm::vec2(0.0f, 1.0f);
            }
        };

        Line LineOf(const Construction::Record& piste)
        {
            Line line;
            const auto traced = Construction::TracedShape(piste);
            line.HalfWidth = traced.HalfWidth;
            for (const auto& point : traced.Points)
            {
                if (!line.Points.IsEmpty() && glm::distance(line.Points.Last(), point) < 1e-3f)
                    continue;
                line.Along.Add(line.Points.IsEmpty() ? 0.0f : line.Along.Last() + glm::distance(line.Points.Last(), point));
                line.Points.Add(point);
            }
            return line;
        }

        // How much of an end of the piste belongs to a lift's station and the people in front of it: no machine goes there.
        f32 KeptFree(const KestrelConstructionComponent& site, glm::vec2 end)
        {
            constexpr f32 kStation = 15.0f; // a piste that ends this near to a station ends at it
            constexpr f32 kClear = 12.0f;
            const bool lift = std::ranges::any_of(site.Records, [&](const Construction::Record& record)
                                                  { return record.Present && record.Kind == Construction::Kind::Lift && record.Shape.Points.Num() >= 2 &&
                                                           (glm::distance(record.Shape.Points[0], end) < kStation || glm::distance(record.Shape.Points.Last(), end) < kStation); });
            return lift ? kClear : 0.0f;
        }

        MachineState* StateOf(Scene& scene)
        {
            auto states = scene.GetAllEntitiesWith<MachineState>();
            return states.begin() == states.end() ? nullptr : &states.get<MachineState>(*states.begin());
        }

        // One batch for each material of each part. The instances carry the place themselves: an entity moved here
        // would be drawn where it was a frame ago (as ValleyVisuals' coaches).
        MachineState& Create(Scene& scene)
        {
            Entity root = scene.CreateEntity("Kestrel Grooming");
            scene.MarkRuntimeOwned(root);
            TArray<MachineState::Batch> batches;
            for (u32 part = 0; part < kModels.size() && Project::HasAssetManager(); ++part)
            {
                const auto model = AssetManager::GetAsset<MeshSource>(AssetHandle(kModels[part].Asset));
                if (!model)
                {
                    OLO_ERROR("[Kestrel] The crews' '{}' did not load; it is not drawn", kModels[part].Path);
                    continue;
                }
                for (i32 piece = 0; piece < model->GetSubmeshes().Num(); ++piece)
                {
                    const auto& submesh = model->GetSubmeshes()[piece];
                    const auto& all = model->GetVertices();
                    const auto& order = model->GetIndices();
                    TArray<Vertex> vertices;
                    TArray<u32> indices;
                    std::unordered_map<u32, u32> kept;
                    const u32 last = std::min(submesh.m_BaseIndex + submesh.m_IndexCount, static_cast<u32>(order.Num()));
                    for (u32 index = submesh.m_BaseIndex; index < last; ++index)
                    {
                        const u32 vertex = order[static_cast<i32>(index)];
                        const auto [slot, fresh] = kept.try_emplace(vertex, static_cast<u32>(vertices.Num()));
                        if (fresh)
                            vertices.Add(all[static_cast<i32>(vertex)]);
                        indices.Add(slot->second);
                    }
                    if (indices.IsEmpty())
                        continue;
                    Submesh whole;
                    whole.m_IndexCount = static_cast<u32>(indices.Num());
                    whole.m_VertexCount = static_cast<u32>(vertices.Num());
                    auto mesh = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));
                    mesh->AddSubmesh(whole);
                    mesh->Build();
                    Entity owner = scene.CreateEntity("Grooming machines");
                    scene.MarkRuntimeOwned(owner);
                    auto& batch = owner.AddComponent<InstancedMeshComponent>();
                    batch.UseGPUSceneHistory = true;
                    batch.CastShadows = true;
                    batch.MeshSource = mesh;
                    batch.OverrideMaterial = model->GetImportedMaterialForSubmesh(static_cast<u32>(piece));
                    batches.Add({ static_cast<u64>(owner.GetUUID()), part });
                }
            }
            auto& state = root.AddComponent<MachineState>();
            state.Batches = std::move(batches);
            return state;
        }

        glm::mat4 FrameOf(const glm::vec3& at, f32 yaw, f32 pitch, f32 roll)
        {
            const auto turned = glm::rotate(glm::translate(glm::mat4(1.0f), at), yaw, glm::vec3(0.0f, 1.0f, 0.0f));
            return glm::rotate(glm::rotate(turned, -pitch, glm::vec3(1.0f, 0.0f, 0.0f)), roll, glm::vec3(0.0f, 0.0f, 1.0f));
        }
    } // namespace

    TArray<Vehicle> Place(const Scene& scene, f64 now)
    {
        TArray<Vehicle> out;
        const auto crew = Snow::CrewAt(scene, now);
        const auto* site = Construction::Find(scene);
        if (!crew || !site || crew->With == Snow::Gear::Boots)
            return out;
        const auto record = std::ranges::find(site->Records, crew->Piste, &Construction::Record::Id);
        if (record == site->Records.end())
            return out;
        const Line line = LineOf(*record);
        if (line.Points.Num() < 2)
            return out;
        // The crew's progress is laid on the part between the stations, so the machine neither waits nor arrives late.
        const f32 top = std::min(KeptFree(*site, line.Points[0]), 0.25f * line.Length());
        const f32 foot = std::min(KeptFree(*site, line.Points.Last()), 0.25f * line.Length());
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        const auto ground = [&](glm::vec2 at)
        {
            const auto height = SampleTerrainGroundHeight(scene, at.x - origin.x, at.y - origin.z);
            return glm::vec3(at.x, height ? *height + origin.y : origin.y, at.y);
        };
        // On the ground under two points `reach` ahead of its middle and behind it, and as level across as the ground is.
        const auto stand = [&](glm::vec2 at, glm::vec2 heading, f32 reach, glm::vec3& position, f32& yaw, f32& pitch, f32& roll)
        {
            const glm::vec3 front = ground(at + heading * reach);
            const glm::vec3 back = ground(at - heading * reach);
            position = 0.5f * (front + back) - glm::vec3(0.0f, kSinks, 0.0f);
            yaw = std::atan2(heading.x, heading.y);
            pitch = std::atan2(front.y - back.y, 2.0f * reach);
            const glm::vec2 left(heading.y, -heading.x);
            roll = std::atan2(ground(at + left * kWide).y - ground(at - left * kWide).y, 2.0f * kWide);
        };
        // Beside each other as far as the piste is wide, the first in front.
        const auto crews = static_cast<i32>(std::clamp<i64>(crew->Crews, 1, kMostCrews));
        const f32 room = std::max(line.HalfWidth - 2.0f, 0.0f);
        const f32 lane = crews > 1 ? std::min(kLane, 2.0f * room / static_cast<f32>(crews - 1)) : 0.0f;
        for (i32 i = 0; i < crews; ++i)
        {
            Vehicle one;
            one.Id = static_cast<u64>(i) + 1;
            one.What = crew->With == Snow::Gear::Machine ? Kind::Groomer : Kind::Roller;
            // Those behind the first wait at the top until there is room.
            one.Driven = std::max(top + crew->Share * (line.Length() - top - foot) - static_cast<f32>(i) * kCrewGap, top);
            const f32 aside = (static_cast<f32>(i) - 0.5f * static_cast<f32>(crews - 1)) * lane;
            const auto at = [&](f32 metres)
            {
                const glm::vec2 heading = line.Heading(metres);
                return line.At(metres) + glm::vec2(heading.y, -heading.x) * aside;
            };
            const glm::vec2 middle = at(one.Driven);
            stand(middle, line.Heading(one.Driven), kTracksReach, one.Position, one.Yaw, one.Pitch, one.Roll);
            // The drag follows the pin, not the line.
            const glm::vec2 pin = middle - line.Heading(one.Driven) * kPin;
            const glm::vec2 pulled = glm::normalize(pin - at(one.Driven - kPin - 2.0f * kRing) + glm::vec2(1e-4f));
            stand(pin - pulled * kRing, pulled, kDragReach, one.Drag, one.DragYaw, one.DragPitch, one.DragRoll);
            if (one.What == Kind::Roller)
            {
                const glm::vec2 heading = line.Heading(one.Driven), left(heading.y, -heading.x);
                for (const i32 man : { 0, 1 })
                {
                    f32 yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
                    auto& puller = one.Men[static_cast<sizet>(man)];
                    stand(middle + heading * kBar + left * (man == 0 ? kBeside : -kBeside), heading, kStep, puller.Position, yaw, pitch, roll);
                    const glm::vec3 ahead(heading.x, std::tan(pitch), heading.y), across(left.x, std::tan(roll), left.y);
                    puller.Ground = glm::normalize(glm::cross(ahead, across));
                }
            }
            out.Add(one);
        }
        return out;
    }

    void Present(Scene& scene)
    {
        Ref<SnowSurfaceMap> map = scene.GetSnowSurface();
        const auto vehicles = Place(scene, GuestCrowd::PresentationSeconds(scene));
        if (map)
        {
            if (vehicles.IsEmpty())
                map->ClearCombFront();
            else
            {
                const auto& first = vehicles[0];
                const bool roller = first.What == Kind::Roller;
                const f32 yaw = roller ? first.Yaw : first.DragYaw;
                const glm::vec2 heading(std::sin(yaw), std::cos(yaw));
                const glm::vec3 at = scene.AbsoluteToRebased(roller ? first.Position : first.Drag);
                map->SetCombFront(glm::vec2(at.x, at.z) - heading * (roller ? 0.0f : kCombs), heading);
            }
        }
        if (!scene.IsRenderingEnabled())
            return;
        auto* state = StateOf(scene);
        if (!state)
        {
            if (vehicles.IsEmpty())
                return;
            state = &Create(scene);
        }
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        for (const auto& batch : state->Batches)
        {
            auto owner = scene.TryGetEntityWithUUID(UUID(batch.Owner));
            if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                continue;
            auto& instances = owner->GetComponent<InstancedMeshComponent>().Instances;
            instances.Reset();
            for (const auto& one : vehicles)
            {
                const bool roller = one.What == Kind::Roller;
                if (roller != (batch.Part == RollerFrame || batch.Part == RollerDrum))
                    continue;
                glm::mat4 frame = batch.Part == Drag ? FrameOf(one.Drag - origin, one.DragYaw, one.DragPitch, one.DragRoll) : FrameOf(one.Position - origin, one.Yaw, one.Pitch, one.Roll);
                if (batch.Part == RollerDrum)
                {
                    // Its model stands where the frame does; it turns about the axle.
                    const glm::vec3 axle(0.0f, kDrumRadius, 0.0f);
                    const f32 turn = std::fmod(one.Driven / kDrumRadius, 2.0f * std::numbers::pi_v<f32>);
                    frame = glm::translate(glm::rotate(glm::translate(frame, axle), turn, glm::vec3(1.0f, 0.0f, 0.0f)), -axle);
                }
                instances.Add(MakeRopeInstance(one.Id * 8 + batch.Part, frame, glm::vec4(1.0f)));
            }
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        for (const Model& model : kModels)
            registry.AddPackagedContent(std::string(model.Path));
    }
} // namespace Kestrel::GroomingVisuals
