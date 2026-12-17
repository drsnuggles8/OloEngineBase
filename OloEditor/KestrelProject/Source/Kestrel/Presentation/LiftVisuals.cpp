#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LiftVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Wind/WindSystem.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <unordered_set>
#include <utility>

namespace Kestrel::LiftVisuals
{
    using namespace OloEngine;

    namespace
    {
        constexpr glm::vec3 kUp(0, 1, 0);
        constexpr glm::vec4 kCable(0.055f, 0.045f, 0.04f, 1);
        constexpr glm::vec4 kSteel(0.19f, 0.24f, 0.24f, 1);
        constexpr glm::vec4 kTimber(0.45f, 0.22f, 0.09f, 1);
        constexpr f32 kReturnRise = 1.25f;
        constexpr f32 kDeckHalfLength = 1.40f;
        constexpr f32 kChairForward = -0.42f;
        constexpr f32 kSeatDrop = 2.40f;
        constexpr f64 kDeckGap = 0.08;

        // Registry handles and the #1930 attachment table in Assets/Models/Lifts.
        struct Parts
        {
            std::string_view Tower;
            u64 TowerAsset;
            std::string_view Carrier;
            u64 CarrierAsset;
            f32 Height;
            f32 Gauge;
        };

        constexpr std::array<Parts, 4> kParts{ {
            { "Models/Lifts/RopeTow/RopeTowPost.gltf", 3329121325424926832ull, {}, 0, 1.12f, 1.8f },
            { "Models/Lifts/TBar/TBarTower.gltf", 7873262816215073066ull, "Models/Lifts/TBar/TBarCarrier.gltf", 13465312571516695807ull, 7.41f, 3.0f },
            { "Models/Lifts/SingleChair/SingleChairTower.gltf", 2289705150573591279ull, "Models/Lifts/SingleChair/SingleChairCarrier.gltf", 4762551842555874171ull, 8.91f, 2.4f },
            { "Models/Lifts/DoubleChair/DoubleChairTower.gltf", 11941075941283540225ull, "Models/Lifts/DoubleChair/DoubleChairCarrier.gltf", 16709541330268048486ull, 10.91f, 4.2f },
        } };

        const Parts& PartsFor(const Lifts::Machine& machine)
        {
            return kParts[(machine.Aerial ? 2 : 0) + (machine.CarrierCapacity > 1 ? 1 : 0)];
        }

        u64 GeometryKey(const Construction::Record& record, u64 fingerprint, const Lifts::Lift* lift)
        {
            CanonicalHasher hash;
            hash.WriteString(record.Definition.ToView());
            hash.WriteU64(fingerprint);
            hash.WriteU64(record.Asset);
            hash.WriteU64(lift ? lift->Id : 0);
            hash.WriteU64(lift ? lift->RegisteredAt : 0);
            if (lift)
                hash.WriteString(lift->Type.ToView());
            for (const glm::vec2 p : record.Shape.Points)
            {
                hash.WriteF32(p.x);
                hash.WriteF32(p.y);
            }
            for (const auto& support : record.Supports)
            {
                hash.WriteF32(support.Distance);
                hash.WriteF32(support.Ground);
                hash.WriteF32(support.Height);
            }
            return hash.Finish();
        }

        bool BuildPath(const Scene& scene, Line& line, const LiftLine::Geometry& geometry)
        {
            // Include the exact stored contact on each train. In between, use
            // the same loaded catenary the crossing and clearance checks used.
            const auto& layout = line.Layout;
            TArray<glm::dvec3> centres;
            for (i32 i = 1; i < layout.Supports.Num(); ++i)
            {
                const auto& a = layout.Supports[i - 1];
                const auto& b = layout.Supports[i];
                const f64 span = b.Distance - a.Distance;
                if (!std::isfinite(span) || span <= 0.0 || b.Distance > LiftLine::kMaxLineMetres)
                    return false;
                const i32 n = std::max(2, static_cast<i32>(std::ceil(span / 4.0)));
                for (i32 j = i == 1 ? 0 : 1; j <= n; ++j)
                {
                    const f64 d = j == n ? b.Distance : a.Distance + span * j / n;
                    const auto p = layout.PointAt(d);
                    centres.Add({ p.x, LiftLine::RopeHeightAt(layout, geometry, d, true), p.y });
                }
            }
            line.Rope = RopePath::Build({ centres.GetData(), static_cast<sizet>(centres.Num()) },
                                        line.Gauge, line.Tow ? kReturnRise : 0.0);
            if (line.Rope.Length() <= 0.0)
                return false;
            if (!line.Machine.Aerial)
            {
                // Skis follow the snow under the uphill strand. The recoil
                // cable can extend without dragging the guest into the air.
                const auto* site = Construction::Find(scene);
                const i32 n = static_cast<i32>(std::ceil(layout.Horizontal / LiftLine::kProfileStep));
                for (i32 j = 0; j <= n; ++j)
                {
                    const f64 fraction = static_cast<f64>(j) / n;
                    const auto point = layout.PointAt(layout.Horizontal * fraction);
                    const auto dir = layout.Direction();
                    const auto at = point + glm::dvec2(dir.y, -dir.x) * (0.5 * line.Gauge);
                    const auto ground = Construction::ReadGroundHeight(scene, *site, glm::vec2(at));
                    line.Ground.Add(ground.value_or(static_cast<f32>(layout.Supports[0].Ground + fraction * layout.Rise)));
                }
            }
            return true;
        }

        f32 GroundAt(const Line& line, glm::vec3 position)
        {
            const f64 along = glm::dot(glm::dvec2(position.x, position.z) - line.Layout.Bottom, line.Layout.Direction());
            const f64 index = std::clamp(along / line.Layout.Horizontal, 0.0, 1.0) * (line.Ground.Num() - 1);
            const auto i = std::min(static_cast<i32>(index), line.Ground.Num() - 2);
            return glm::mix(line.Ground[i], line.Ground[i + 1], static_cast<f32>(index - i));
        }

        glm::mat4 SupportFrame(const Line& line, const LiftLine::Support& support)
        {
            const auto p = line.Layout.PointAt(support.Distance);
            return glm::rotate(glm::translate(glm::mat4(1), glm::vec3(p.x, support.Ground, p.y)),
                               static_cast<f32>(line.Layout.Heading()), kUp);
        }

        // Every owner is a transient scene entity. No views, renderer passes or
        // saves own a second copy of this history.
        Entity Owner(Scene& scene, TArray<u64>& owners, const std::string& name)
        {
            Entity entity = scene.CreateEntity(name);
            scene.MarkRuntimeOwned(entity);
            owners.Add(static_cast<u64>(entity.GetUUID()));
            return entity;
        }

        InstancedMeshComponent& Batch(Scene& scene, TArray<u64>& owners, const std::string& name, const Ref<MeshSource>& source)
        {
            auto owner = Owner(scene, owners, name);
            auto& batch = owner.AddComponent<InstancedMeshComponent>();
            batch.UseGPUSceneHistory = true;
            batch.CastShadows = false;
            batch.MeshSource = source;
            return batch;
        }

        Ref<MeshSource> Part(u64 handle, bool loadModels)
        {
            if (!loadModels || !Project::HasAssetManager())
                return {};
            auto result = AssetManager::GetAsset<MeshSource>(AssetHandle(handle));
            if (!result)
                OLO_CORE_ERROR("[Kestrel] Lift part {} could not be loaded", handle);
            return result;
        }

        // The rigid instancing path uses one material for every section.
        // Keep every triangle, but submit the combined index range once.
        Ref<MeshSource> RigidMesh(TArray<Vertex> vertices, TArray<u32> indices)
        {
            Submesh whole;
            whole.m_IndexCount = static_cast<u32>(indices.Num());
            whole.m_VertexCount = static_cast<u32>(vertices.Num());
            auto mesh = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));
            mesh->AddSubmesh(whole);
            mesh->Build();
            return mesh;
        }

        // Alter only the shaft between the fixed footing and the intact head.
        void FitTower(TArray<Vertex>& vertices, f32 nominal, f32 height)
        {
            const f32 shoulder = nominal > 2.0f ? nominal - 1.6f : 0.65f;
            constexpr f32 base = 0.25f;
            const f32 stretch = 1.0f + (height - nominal) / (shoulder - base);
            for (auto& vertex : vertices)
            {
                const f32 y = vertex.Position.y;
                vertex.Position.y += (height - nominal) * glm::clamp((y - base) / (shoulder - base), 0.0f, 1.0f);
                if (y > base && y < shoulder && glm::length(vertex.Normal) > 1e-6f)
                {
                    vertex.Normal.y /= stretch;
                    vertex.Normal = glm::normalize(vertex.Normal);
                }
            }
        }

        Ref<MeshSource> RigidPart(u64 asset, bool loadModels, f32 nominal = 0, f32 height = 0)
        {
            const auto model = Part(asset, loadModels);
            if (!model)
                return {};
            TArray<Vertex> vertices(model->GetVertices());
            if (std::abs(nominal - height) >= 1e-4f)
                FitTower(vertices, nominal, height);
            return RigidMesh(std::move(vertices), model->GetIndices());
        }

        // Fit the platform under the seated rider, without moving the rider
        // off the chair. Check the actual rope chords up to the deck edge.
        f32 DeckHeight(const Line& line, const LiftLine::Support& support, bool upper)
        {
            const auto& points = line.Rope.Points();
            const auto* bottom = points.GetData();
            const auto* top = std::lower_bound(bottom, bottom + points.Num(), line.Rope.Outgoing(),
                                               [](const auto& p, f64 arc)
                                               { return p.Arc < arc; });
            const i32 step = upper ? -1 : 1;
            f64 reach = kDeckHalfLength - step * kChairForward;
            f64 lowest = support.Ground + support.Height;
            for (auto p = upper ? top : bottom; p != (upper ? bottom : top) && reach > 0.0; p += step)
            {
                const auto delta = p[step].Position - p->Position;
                const f64 span = glm::length(glm::dvec2(delta.x, delta.z));
                lowest = std::min(lowest, p->Position.y + delta.y * std::min(1.0, reach / span));
                reach -= span;
            }
            // Keep the nominal 8 cm gap at the wheel where possible.
            // A 0.28 m seat offset can drop at most 2.8 cm at 0.1 rad.
            return static_cast<f32>(std::min(support.Height - kDeckGap, lowest - support.Ground - 0.03) - kSeatDrop);
        }

        // A compact drive frame, boarding deck and spoked wheel. Even at an
        // end-cap the ground contact fits inside the reserved corridor.
        void AddStation(Line& line, TArray<InstanceData>& parts, i32 end)
        {
            const auto& support = end == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
            const auto base = SupportFrame(line, support);
            const f32 height = static_cast<f32>(support.Height);
            const f32 radius = line.Gauge * 0.5f;
            const auto box = [&](glm::vec3 point, glm::vec3 size, glm::vec4 color, f32 yaw = 0.0f)
            {
                const auto model = glm::scale(glm::rotate(glm::translate(base, point), yaw, kUp), size);
                parts.Add(MakeRopeInstance(static_cast<u64>(parts.Num() + 1), model, color));
            };
            box({ 0, 0, 0 }, { 1.0f, 0.9f, 1.0f }, kSteel);
            box({ 0, height * 0.5f, 0 }, { 0.46f, height, 0.46f }, kTimber);
            if (line.Machine.Aerial)
            {
                const f32 deck = end == 0 ? DeckHeight(line, support, false) : line.UnloadDeck;
                box({ radius, deck - 0.1f, 0 }, { 1.8f, 0.2f, 2 * kDeckHalfLength }, kTimber);
                for (f32 z : { -0.85f, 0.85f })
                    box({ radius, (deck - 0.5f) * 0.5f, z }, { 0.22f, deck + 0.5f, 0.22f }, kSteel);
            }
            box({ 0, height + 0.2f, 0 }, { 0.8f, 0.65f, 0.8f }, kSteel);
            constexpr f32 pi = std::numbers::pi_v<f32>;
            const f32 rise = line.Tow ? kReturnRise : 0.0f;
            for (int i = 0; i < 32; ++i)
            {
                const f32 angle = pi * static_cast<f32>(i) / 16.0f;
                const f32 y = height + 0.5f * rise * (1.0f - std::cos(angle));
                const f32 r = radius - 0.08f;
                box({ r * std::cos(angle), y, -r * std::sin(angle) }, { 0.12f, 0.15f, radius * 0.21f }, kSteel, angle);
            }
        }

        void CreateOwners(Scene& scene, Line& line, bool loadModels)
        {
            const auto anchor = glm::vec3(line.Rope.Points()[0].Position);
            constexpr f32 thickness = 0.075f;
            // Keep a single linked record for both runs. The active view
            // widens subpixel chords in the opaque vertex programs.
            const auto mesh = loadModels ? line.Rope.BakeStrands(*MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource(),
                                                                 anchor, thickness)
                                         : Ref<MeshSource>{};
            auto& strand = Batch(scene, line.Owners, "Lift rope", mesh);
            strand.Instances.Add(MakeStrandInstance(scene.AbsoluteToRebased(anchor), thickness, kCable));
            if (loadModels)
            {
                for (i32 i = 0; i < 2; ++i)
                {
                    auto label = Owner(scene, line.Owners, "Lift station");
                    line.Labels[i] = line.Owners.Last();
                    const auto& s = i == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
                    auto& transform = label.GetComponent<TransformComponent>();
                    transform.Translation = scene.AbsoluteToRebased(glm::vec3(SupportFrame(line, s)[3]) + kUp * static_cast<f32>(s.Height + 1.5));
                    transform.Scale = glm::vec3(0.46f);
                    label.AddComponent<TextComponent>().DropShadow = true;
                }
            }
        }

        void Clear(Scene& scene, const TArray<u64>& owners)
        {
            for (const u64 id : owners)
            {
                if (auto owner = scene.TryGetEntityWithUUID(UUID(id)))
                    scene.DestroyEntity(*owner);
            }
        }

        bool OwnersIntact(Scene& scene, const Line& line)
        {
            if (line.Owners.IsEmpty())
                return false;
            const auto rope = scene.TryGetEntityWithUUID(UUID(line.Owners[0]));
            if (!rope || !rope->HasComponent<InstancedMeshComponent>())
                return false;
            for (const auto id : line.Labels)
            {
                if (!id)
                    continue;
                const auto label = scene.TryGetEntityWithUUID(UUID(id));
                if (!label || !label->HasComponent<TextComponent>() || !label->HasComponent<TransformComponent>())
                    return false;
            }
            return true;
        }

        // Pack whole lines into stable ranges only when the layout changes.
        // New owners start fresh motion histories, so removing one line
        // cannot give its old slot's velocity to a different lift.
        void PackLines(Scene& scene, World& world, bool loadModels)
        {
            Clear(scene, world.SharedOwners);
            world.SharedOwners.Reset();
            if (world.Lines.empty())
                return;
            const auto cube = loadModels ? MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource() : Ref<MeshSource>{};
            const glm::vec4 origin(scene.RebasedToAbsolute(glm::vec3(0)), 0);
            std::map<std::pair<u64, f32>, u64> batches;
            const auto group = [&](u64& id, i32 count, const char* name, auto source) -> InstancedMeshComponent&
            {
                constexpr i32 limit = CommandBucketConfig::kMaxDispatchableMeshInstances;
                if (id)
                {
                    auto& existing = scene.TryGetEntityWithUUID(UUID(id))->GetComponent<InstancedMeshComponent>();
                    if (existing.Instances.Num() <= limit - count)
                        return existing;
                }
                auto& created = Batch(scene, world.SharedOwners, name, source());
                id = world.SharedOwners.Last();
                return created;
            };
            u64 stations = 0;
            for (auto& [record, line] : world.Lines)
            {
                const auto& parts = PartsFor(line.Machine);
                for (i32 i = 1; i + 1 < line.Layout.Supports.Num(); ++i)
                {
                    const auto& support = line.Layout.Supports[i];
                    const auto height = static_cast<f32>(support.Height);
                    auto& id = batches[{ parts.TowerAsset, height }];
                    auto& towers = group(id, 1, "Lift tower", [&]()
                                         { return RigidPart(parts.TowerAsset, loadModels, parts.Height, height); });
                    auto frame = SupportFrame(line, support);
                    frame[3] -= origin;
                    towers.Instances.Add(MakeRopeInstance(static_cast<u64>(towers.Instances.Num() + 1), frame, glm::vec4(1)));
                }
                auto& moving = batches[{ parts.CarrierAsset, 0.0f }];
                auto& carriers = group(moving, line.Grips.Num(), line.Tow ? "Rope bindings" : "Lift carriers",
                                       [&]()
                                       { return line.Tow ? cube : RigidPart(parts.CarrierAsset, loadModels); });
                line.Moving = moving;
                line.FirstCarrier = carriers.Instances.Num();
                carriers.Instances.SetNum(line.FirstCarrier + line.Grips.Num());

                TArray<InstanceData> fixed;
                for (i32 end = 0; end < 2; ++end)
                    AddStation(line, fixed, end);
                constexpr i32 signals = 2 * (4 + 1); // four spokes and one arm per terminal
                auto& boxes = group(stations, fixed.Num() + signals, "Bullwheels and signals", [&]()
                                    { return cube; });
                for (auto& member : fixed)
                {
                    member.Transform[3] -= origin;
                    boxes.Instances.Add(MakeRopeInstance(static_cast<u64>(boxes.Instances.Num() + 1), member.Transform, member.Color));
                }
                line.Signals = stations;
                line.FirstSignal = boxes.Instances.Num();
                boxes.Instances.SetNum(line.FirstSignal + signals);
            }
        }

        // Sample at the grip, including when a frame steps over deck contact.
        f32 GripRoll(const Line& line, i32 id, const glm::mat4& frame, f64 displayed, const WindSettings& wind)
        {
            const f32 t = static_cast<f32>(std::max(0.0, displayed - line.Started));
            const auto velocity = WindSystem::GetWindAtPoint(wind, glm::vec3(frame[3]), static_cast<f32>(std::fmod(displayed, 86400.0)));
            const f32 lateral = glm::dot(velocity, glm::vec3(frame[0])) * 0.004f;
            const f32 start = 0.04f * std::sin(3.0f * t) * std::exp(-0.7f * t);
            const f32 bound = std::min(line.SwingLimit, 0.1f);
            const f32 target = std::clamp(lateral + start, -bound, bound);
            // Wind may have reversed during the hold. Ease out of
            // the frozen pose over the first second of the restart.
            return t < 1.0f && !line.HeldRoll.IsEmpty()
                       ? glm::mix(line.HeldRoll[id], target, glm::smoothstep(0.0f, 1.0f, t))
                       : target;
        }

        // Reconstruct the nearest dispatch epoch from the saved millisecond
        // remainder. The simulation deliberately stores no revolution count.
        void Advance(Line& line, const Lifts::Lift* lift, f64 now, f64 displayed, f64 testStart, const WindSettings& wind)
        {
            const auto& machine = line.Machine;
            const f64 speed = machine.RopeSpeedMm * 0.001;
            const f64 pitch = speed * machine.IntervalMs * 0.001;
            const CarrierInstances grips(line.Rope, pitch * line.ArcScale);
            const bool stopped = line.Status.State == Lifts::LiftState::Stopped;
            const bool testing = line.Status.State == Lifts::LiftState::TestRun;
            const bool reset = line.Displayed < 0.0 || displayed < line.Displayed;
            // A closure can start and end between two simulation ticks.
            // Freeze the same clock for the drive and its passengers. Resume
            // from that instant until a new tick supplies the actual phase.
            const f64 previousTime = line.RiderTime;
            if (reset || testing || line.RiderTime < now)
                line.RiderTime = stopped ? now : displayed;
            else if (!stopped)
                line.RiderTime += displayed - line.Displayed;
            if (testing)
            {
                // Empty test runs have no dispatch phase. A test commanded
                // between ticks must not replay the stopped part of the tick.
                const f64 from = reset ? testStart : std::max(testStart, line.Displayed);
                line.Travel += std::max(0.0, displayed - from) * speed;
            }
            else if (reset || !stopped)
            {
                const f64 elapsed = std::max(line.RiderTime - now, 0.0);
                const f64 phase = (lift ? lift->CarrierPhaseMs * 0.001 : 0.0) + elapsed;
                const f64 expected = line.Travel + (line.RiderTime - previousTime) * speed;
                line.Travel = reset ? phase * speed : expected + std::remainder(phase * speed - expected, pitch);
            }
            // A newly built or restored stopped line shows upright grips.
            // Its first start must ease from that pose even in crosswind.
            if (stopped && reset && line.SwingLimit > 0.0f)
                line.HeldRoll.SetNumZeroed(grips.Count());
            else if (stopped && line.Started >= 0.0 && line.SwingLimit > 0.0f)
            {
                line.HeldRoll.Reset();
                line.HeldRoll.Reserve(line.Grips.Num());
                for (const auto& grip : line.Grips)
                    line.HeldRoll.Add(std::atan2(grip[0].y, grip[1].y));
            }
            if (stopped)
                line.Started = -1.0;
            else if (line.Started < 0.0 || reset)
                line.Started = displayed;
            line.Displayed = displayed;
            // Hold the entire sampled frame, including roll. A cold start
            // still needs to reconstruct the grips from the saved phase.
            if (stopped && !reset)
                return;
            line.Grips.SetNum(grips.Count());
            line.Arcs.SetNum(grips.Count());
            for (i32 id = 0; id < grips.Count(); ++id)
            {
                const f64 arc = grips.Arc(id, line.Travel * line.ArcScale);
                line.Arcs[id] = arc;
                auto frame = line.Rope.Grip(arc);
                // A short, damped response to starting the drive, plus the
                // ambient crosswind. Never decide to close the lift here.
                if (line.SwingLimit > 0.0f && !stopped)
                {
                    frame = glm::rotate(frame, GripRoll(line, id, frame, displayed, wind), glm::vec3(0, 0, 1));
                }
                line.Grips[id] = frame;
            }
        }

        // Dispatch floors the pass second. Choose the closest actual pass
        // instead of putting the skier at a separately interpolated position.
        void PlaceRider(World& world, Line& line, const Lifts::Rider& rider, f64 age, u32 seat, f64 delivery,
                        const WindSettings& wind, const Construction::GroundHeightQuery& ground, bool delayed)
        {
            const f64 speed = line.Machine.RopeSpeedMm * 0.001;
            const f64 pitch = speed * line.Machine.IntervalMs * 0.001;
            const i32 count = line.Grips.Num();
            if (count == 0)
                return;
            const auto cycles = static_cast<i64>(std::round((speed * age - line.Travel) / pitch));
            const i32 id = static_cast<i32>((cycles % count + count) % count);
            RiderPose pose;
            pose.Lift = line.Lift;
            const f32 across = line.Tow ? 0.29f : (line.Machine.CarrierCapacity > 1 ? (seat == 0 ? -0.28f : 0.28f) : 0.0f);
            // Chair clip pelvis 0.595 above the root, slats 1.89 below
            // the grip. Keep the same offsets at the start of the ramp.
            const f32 forward = line.Machine.Aerial ? kChairForward : (line.Tow ? -0.26f : 0.12f);
            // Compare distance from this dispatch before wrapping to the
            // carrier ID. Just below zero is the bottom of the lift, even
            // though the wrapped arc is nearly a full circuit.
            const f64 distance = line.Travel + static_cast<f64>(cycles) * pitch;
            const f64 deckDistance = line.Rope.Outgoing() / line.ArcScale;
            if (distance >= deckDistance)
            {
                // A short trip can reach the deck before the rounded machine
                // time. Wait there instead of following the return. A long
                // cable starts its glide at contact, with no catch-up jump.
                const f64 pastDeck = (distance - deckDistance) / speed;
                // Several carriers can clear the platform in one tick. Keep
                // their occupants gliding apart while they await handoff,
                // otherwise clamping to the unload time stacks every row.
                const f64 remaining = delivery - line.RiderTime;
                const f64 leaving = std::clamp(line.Machine.UnloadSeconds - remaining, 0.0, pastDeck);
                // A late chair may have only a fraction of a second left.
                const f64 ramp = std::clamp(pastDeck + remaining, 0.0, static_cast<f64>(line.Machine.UnloadSeconds));
                // A FIFO hold can put several chairs on the deck at once.
                // Keep walking at the run-out speed during that extra wait.
                const f64 waiting = delayed ? pastDeck - leaving : 0.0;
                // Normally glide at 1 m/s. Even a late chair needs room to
                // cross the deck and descend before the fixed delivery time.
                constexpr f64 edge = kDeckHalfLength - kChairForward;
                const f64 length = line.Machine.Aerial ? std::max(ramp, 2.0 * edge) : ramp;
                const f64 progress = leaving < ramp ? leaving / ramp : 1.0;
                const f64 exit = length * progress + 0.2 * (waiting + std::max(0.0, leaving - ramp));
                pose.Transform = glm::translate(SupportFrame(line, line.Layout.Supports.Last()),
                                                glm::vec3(0.5f * line.Gauge + across, 0.0f, forward + static_cast<f32>(exit)));
                f32 descent = 1.0f;
                f32 seatHeight = pose.Transform[3].y;
                if (line.Machine.Aerial && leaving < ramp)
                {
                    // The chair turns away. Freeze its roll at contact for
                    // this pass, even across a hold or a change in wind.
                    const auto grip = line.Rope.Grip(line.Rope.Outgoing());
                    // A long FIFO hold can outlast a complete circuit.
                    // Another pass of this grip needs its own contact.
                    auto* contact = line.Contacts.FindByPredicate([&](const auto& entry)
                                                                  { return entry.Pass == cycles; });
                    if (!contact)
                    {
                        const f32 roll = line.Started < 0.0 ? 0.0f : GripRoll(line, id, grip, line.Displayed - pastDeck, wind);
                        line.Contacts.Add(Line::DeckContact{ cycles, roll, true });
                        contact = &line.Contacts.Last();
                    }
                    contact->Valid = true;
                    const auto rolled = glm::rotate(grip, contact->Roll, glm::vec3(0, 0, 1));
                    const auto seated = glm::translate(rolled, glm::vec3(across, -kSeatDrop, forward + static_cast<f32>(exit)));
                    // A FIFO hold can carry the rider past the edge before
                    // the nominal glide starts. Height follows distance.
                    descent = static_cast<f32>(std::clamp((exit - edge) / (length - edge), 0.0, 1.0));
                    const f32 weight = 1.0f - std::max(static_cast<f32>(progress), descent);
                    // Settle onto the platform over the first half metre,
                    // including when the approach lowered it below the seat.
                    const f32 deckTop = pose.Transform[3].y + line.UnloadDeck;
                    seatHeight = glm::mix(seated[3].y, deckTop, glm::smoothstep(0.0f, 0.5f, static_cast<f32>(exit)));
                    pose.Transform[3] = glm::mix(pose.Transform[3], seated[3], weight);
                    pose.Transform = glm::rotate(pose.Transform, weight * contact->Roll, glm::vec3(0, 0, 1));
                }
                if (line.Machine.Aerial)
                {
                    auto& root = pose.Transform[3];
                    const auto snow = descent > 0.0f && ground ? ground({ root.x, root.z }) : std::nullopt;
                    const f32 landing = snow.value_or(static_cast<f32>(line.Layout.Supports.Last().Ground));
                    root.y = std::max(landing, glm::mix(seatHeight, landing, descent));
                }
            }
            else
            {
                ++line.Occupied;
                pose.Grip = id;
                pose.Seated = line.Machine.Aerial;
                pose.Transform = glm::translate(line.Grips[id], glm::vec3(across, pose.Seated ? -kSeatDrop : 0.0f, forward));
            }
            if (!line.Machine.Aerial)
            {
                const auto& root = pose.Transform[3];
                const auto snow = ground ? ground({ root.x, root.z }) : std::nullopt;
                pose.Transform[3].y = snow ? *snow : GroundAt(line, glm::vec3(root));
            }
            world.Riders.insert_or_assign(rider.Id, pose);
        }

        void Board(World& world, Line& line, const Lifts::Lift& lift, f64 now, bool disruption, const WindSettings& wind,
                   const Construction::GroundHeightQuery& ground)
        {
            line.Queue = lift.QueueLength();
            line.Occupied = 0;
            const auto& machine = line.Machine;
            const u64 ride = Lifts::RideSeconds(machine, lift.LengthMetres);
            const f64 interval = machine.IntervalMs * 0.001;
            const f64 lastPass = now - (lift.CarrierPhaseMs % machine.IntervalMs) * 0.001;
            const auto recorded = [&](const Lifts::Rider& rider) -> const Line::Boarding*
            {
                const auto it = line.Delayed.find(rider.Id);
                return it != line.Delayed.end() && it->second.Delivery == rider.Since ? &it->second : nullptr;
            };
            for (i32 begin = static_cast<i32>(lift.LineHead); begin < lift.Line.Num();)
            {
                const auto& front = lift.Line[begin];
                const f64 delivery = static_cast<f64>(front.Since);
                if (const auto* known = recorded(front))
                {
                    const bool delayed = known->Pass < delivery - static_cast<f64>(ride);
                    PlaceRider(world, line, front, line.RiderTime - known->Pass, known->Seat, delivery, wind, ground, delayed);
                    ++begin;
                    continue;
                }

                // Reconstruct only contiguous unobserved boardings. Work
                // backwards from the last possible pass, strictly before
                // any recorded chair sharing this FIFO deadline.
                const f64 nominal = delivery - static_cast<f64>(ride);
                f64 latest = std::min(nominal, lastPass);
                i32 end = begin + 1;
                while (end < lift.Line.Num() && lift.Line[end].Since == front.Since)
                {
                    if (const auto* next = recorded(lift.Line[end]))
                    {
                        latest = std::min(latest, next->Pass - interval);
                        break;
                    }
                    ++end;
                }
                const u32 capacity = machine.CarrierCapacity;
                const u32 padding = (capacity - static_cast<u32>(end - begin) % capacity) % capacity;
                for (i32 i = begin; i < end; ++i)
                {
                    const auto& rider = lift.Line[i];
                    const u32 row = static_cast<u32>(end - 1 - i) / capacity;
                    const u32 rank = static_cast<u32>(i - begin);
                    const u32 seat = rank < capacity - padding ? rank : (rank + padding) % capacity;
                    const f64 pass = latest - row * interval;
                    const bool delayed = pass < nominal;
                    if (delayed)
                        line.Delayed.insert_or_assign(rider.Id, Line::Boarding{ pass, rider.Since, seat });
                    PlaceRider(world, line, rider, line.RiderTime - pass, seat, delivery, wind, ground, delayed);
                }
                begin = end;
            }

            // Between ticks only project seats already waiting in the FIFO,
            // using the machine's loading credit. No synthetic arrivals. The
            // next tick replaces every prediction with the actual passengers.
            // A hold keeps seats already shown boarding until the next tick.
            const f64 elapsed = line.RiderTime - now;
            if (line.Status.State == Lifts::LiftState::TestRun || elapsed <= 0.0)
                return;
            u32 credit = lift.LoadCredit;
            // Match Dispatch's integer milliseconds and whole-second
            // delivery. Only the grip selection uses the exact pass time.
            const u64 first = machine.IntervalMs - lift.CarrierPhaseMs % machine.IntervalMs;
            // Later projected passes cannot overtake earlier ones on this
            // machine. Only the last existing rider can delay them.
            const u64 last = lift.OnLine() > 0 ? lift.Line.Last().Since : 0;
            for (u64 ms = first; line.Queue > 0; ms += machine.IntervalMs)
            {
                const f64 pass = now + static_cast<f64>(ms) / 1000.0;
                if (pass > line.RiderTime)
                    break;
                const u64 nominal = static_cast<u64>(now) + ms / 1000 + ride;
                const u64 delivery = std::max(last, nominal);
                // Dispatch records only successful boardings for this pass.
                u32 boarded = 0;
                for (u32 slot = 0; slot < machine.CarrierCapacity && line.Queue > 0; ++slot)
                {
                    const auto& front = lift.Queue[lift.Queue.Num() - static_cast<i32>(line.Queue)];
                    credit += disruption ? machine.LoadingPercent[static_cast<u32>(front.Level)] : 100u;
                    if (credit < 100)
                        continue;
                    credit -= 100;
                    // A tie obscures the seat group but adds no waiting time.
                    if (nominal <= last)
                        line.Delayed.insert_or_assign(front.Id, Line::Boarding{ pass, delivery, boarded });
                    PlaceRider(world, line, front, line.RiderTime - pass, boarded, static_cast<f64>(delivery), wind, ground, nominal < last);
                    ++boarded;
                    --line.Queue;
                }
            }
        }

        void Publish(Scene& scene, const Line& line, const glm::quat& labelRotation)
        {
            const glm::vec4 origin(scene.RebasedToAbsolute(glm::vec3(0)), 0);
            auto moving = *scene.TryGetEntityWithUUID(UUID(line.Moving));
            auto signals = *scene.TryGetEntityWithUUID(UUID(line.Signals));
            auto& carriers = moving.GetComponent<InstancedMeshComponent>();
            auto& wheels = signals.GetComponent<InstancedMeshComponent>();
            const auto write = [&](InstancedMeshComponent& batch, i32 index, glm::mat4 transform, glm::vec4 tint)
            {
                transform[3] -= origin;
                auto& list = batch.Instances;
                list[index] = MakeRopeInstance(static_cast<u64>(index + 1), transform, tint);
            };
            const auto state = line.Status.State;
            const bool stopped = state == Lifts::LiftState::Stopped;
            const bool testing = state == Lifts::LiftState::TestRun;
            const glm::vec4 signal = stopped ? glm::vec4(0.9f, 0.06f, 0.025f, 1) : testing ? glm::vec4(1, 0.65f, 0.02f, 1)
                                                                                           : glm::vec4(0.1f, 0.6f, 0.28f, 1);
            for (i32 i = 0; i < line.Grips.Num(); ++i)
            {
                auto frame = line.Grips[i];
                if (line.Tow)
                    frame = glm::scale(frame, glm::vec3(0.11f, 0.11f, 0.65f));
                else if (line.Machine.Aerial)
                    frame = glm::rotate(frame, std::numbers::pi_v<f32>, kUp);
                else if (line.Arcs[i] <= line.Rope.Outgoing())
                {
                    const f32 drop = frame[3].y - GroundAt(line, glm::vec3(frame[3])) - 0.83f;
                    frame = glm::scale(frame, glm::vec3(1, std::max(drop, 0.1f) / 2.97f, 1));
                }
                write(carriers, line.FirstCarrier + i, frame, line.Tow ? signal : glm::vec4(1));
            }
            carriers.InvalidateMergedCache();
            const auto label = state == Lifts::LiftState::Closing ? std::string("Closing") : stopped || testing ? std::string(Lifts::Describe(line.Status.Cause))
                                                                                                                : std::format("Open   {} waiting   {} riding", line.Queue, line.Occupied);
            i32 slot = line.FirstSignal;
            for (i32 end = 0; end < 2; ++end)
            {
                const auto& support = end == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
                auto hub = glm::translate(SupportFrame(line, support), kUp * static_cast<f32>(support.Height));
                if (line.Tow)
                    hub = glm::translate(hub, kUp * (0.5f * kReturnRise));
                const auto angle = static_cast<f32>(std::remainder(-2.0 * line.Travel * line.ArcScale / line.Gauge, 2 * std::numbers::pi));
                for (i32 spoke = 0; spoke < 4; ++spoke)
                {
                    const auto spin = glm::rotate(hub, angle + static_cast<f32>(spoke) * std::numbers::pi_v<f32> * 0.25f, kUp);
                    write(wheels, slot++, glm::scale(spin, glm::vec3(line.Gauge - 0.12f, 0.09f, 0.12f)), spoke == 0 ? signal : kSteel);
                }
                // Semaphore position distinguishes test, open and shut in monochrome.
                auto arm = glm::translate(hub, kUp * 0.75f);
                arm = glm::rotate(arm, stopped ? 0.0f : testing ? 0.75f
                                                                : 1.57f,
                                  glm::vec3(0, 0, 1));
                write(wheels, slot++, glm::scale(arm, glm::vec3(1.7f, 0.22f, 0.22f)), signal);
                if (line.Labels[end])
                {
                    auto entity = *scene.TryGetEntityWithUUID(UUID(line.Labels[end]));
                    entity.GetComponent<TransformComponent>().SetRotation(labelRotation);
                    entity.GetComponent<TextComponent>().TextString = label;
                }
            }
            wheels.InvalidateMergedCache();
        }

    } // namespace

    void Present(Scene& scene, World& world, f64 displayed, bool loadModels)
    {
        world.Riders.clear();
        world.Boarded.clear();
        const auto* site = Construction::Find(scene);
        const auto* lifts = Lifts::Find(scene);
        const auto content = Content::ForScene(scene);
        const auto now = static_cast<f64>(Clock::Now(scene));
        std::unordered_map<u64, const Lifts::Lift*> operated;
        if (lifts)
        {
            for (const auto& lift : lifts->Operated)
                operated.emplace(lift.ConstructionObject, &lift);
        }
        std::unordered_set<u64> present;
        bool repack = std::ranges::any_of(world.SharedOwners, [&](u64 id)
                                          {
            const auto entity = scene.TryGetEntityWithUUID(UUID(id));
            return !entity || !entity->HasComponent<InstancedMeshComponent>(); });
        if (site && content)
        {
            for (const auto& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Lift || record.Supports.Num() < 2)
                    continue;
                const auto it = operated.find(record.Id);
                const auto* lift = it == operated.end() ? nullptr : it->second;
                const u64 key = GeometryKey(record, content->GetFingerprint().Value, lift);
                auto& line = world.Lines[record.Id];
                const bool reset = line.Fingerprint != key || displayed < line.Displayed || line.Rope.Length() <= 0.0;
                if (reset)
                {
                    repack = true;
                    Clear(scene, line.Owners);
                    line = Line{};
                    const auto* type = content->Find(record.Definition.ToView());
                    const auto geometry = type ? LiftLine::GeometryOf(*type) : std::nullopt;
                    const auto* drive = lift ? content->Find(lift->Type.ToView()) : type;
                    const auto machine = drive ? Lifts::MachineOf(*drive) : std::nullopt;
                    auto layout = Construction::LiftLineOf(scene, record.Id);
                    if (!geometry || !machine || !layout)
                        continue;
                    line.Layout = std::move(*layout);
                    line.Machine = *machine;
                    line.Gauge = PartsFor(*machine).Gauge;
                    line.Tow = !machine->Aerial && machine->CarrierCapacity == 1;
                    line.SwingLimit = static_cast<f32>(geometry->SwingRadians);
                    line.Fingerprint = key;
                    line.Lift = lift ? lift->Id : 0;
                    if (!BuildPath(scene, line, *geometry))
                        continue;
                    if (machine->Aerial)
                        line.UnloadDeck = DeckHeight(line, line.Layout.Supports.Last(), true);
                    if (lift)
                    {
                        // Keep nominal pitch and speed unless sag would consume
                        // the unloading window. Dispatch floors the pass second,
                        // so allow for up to one second of rounding and reserve
                        // a quarter second to get off. Map the entire drive
                        // (spacing, travel and wheels) to the same cable units.
                        const f64 crossing = line.Rope.Outgoing() / (machine->RopeSpeedMm * 0.001);
                        const auto ride = Lifts::RideSeconds(*machine, lift->LengthMetres);
                        const f64 latest = std::max(0.001, ride - 1.25);
                        line.ArcScale = std::max(1.0, crossing / latest);
                    }
                }
                // Render resources can disappear in Play. Only a new layout
                // or a rewind invalidates the sampled drive and its riders.
                const bool changeModels = loadModels != (line.Labels[0] != 0);
                if (changeModels || !OwnersIntact(scene, line))
                {
                    repack |= changeModels;
                    Clear(scene, line.Owners);
                    line.Owners.Reset();
                    line.Labels = {};
                    CreateOwners(scene, line, loadModels);
                }
                present.insert(record.Id);
                line.Status = lift ? Lifts::StatusOf(scene, *lift) : Lifts::Status{ Lifts::LiftState::Stopped, Lifts::StopCause::NotInNetwork };
                Advance(line, lift, now, displayed, static_cast<f64>(record.TestReadyAt) - site->TestDurationSeconds, scene.GetWindSettings());
                if (lift)
                {
                    // Surface riders share one terrain overlay. A chair
                    // needs a point query only after clearing the platform.
                    for (auto& contact : line.Contacts)
                        contact.Valid = false;
                    const auto board = [&](const Construction::GroundHeightQuery& ground)
                    { Board(world, line, *lift, now, lifts->LoadingDisruption, scene.GetWindSettings(), ground); };
                    if (line.Machine.Aerial)
                        board([&](glm::vec2 point)
                              { return Construction::ReadGroundHeight(scene, *site, point); });
                    else if ((lift->QueueLength() == 0 && lift->OnLine() == 0) ||
                             !Construction::WithGroundHeights(scene, *site, Construction::TerrainRead::Preview,
                                                              [&](const auto& query, const auto&, const auto&)
                                                              { board(query); })
                                  .Accepted)
                        board({});
                    line.Contacts.RemoveAll([](const auto& contact)
                                            { return !contact.Valid; });
                    world.Boarded.emplace(lift->Id, lift->QueueLength() - line.Queue);
                    if (!line.Delayed.empty())
                        std::erase_if(line.Delayed, [&](const auto& entry)
                                      {
                            const auto pose = world.Riders.find(entry.first);
                            return pose == world.Riders.end() || pose->second.Lift != line.Lift; });
                }
            }
        }
        std::erase_if(world.Lines, [&](const auto& item)
                      {
            if (present.contains(item.first))
                return false;
            repack = true;
            Clear(scene, item.second.Owners);
            return true; });
        if (repack)
            PackLines(scene, world, loadModels);
        // Face both signs towards the gameplay camera without rotating the station.
        const Entity camera = loadModels ? scene.GetPrimaryCameraEntity() : Entity{};
        const auto labelRotation = camera ? scene.ComputeWorldTRS(camera).Rotation : glm::quat(1, 0, 0, 0);
        for (const auto& [id, line] : world.Lines)
            Publish(scene, line, labelRotation);
    }

    void Register(GameModuleRegistry& registry)
    {
        for (const auto& part : kParts)
        {
            registry.AddPackagedContent(std::string(part.Tower));
            if (!part.Carrier.empty())
                registry.AddPackagedContent(std::string(part.Carrier));
        }
    }
} // namespace Kestrel::LiftVisuals
