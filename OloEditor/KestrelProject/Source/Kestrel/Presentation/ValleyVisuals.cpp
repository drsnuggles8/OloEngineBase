#include "OloEnginePCH.h"

#include "Kestrel/Presentation/ValleyVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/LiftBoarding.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Kestrel::ValleyVisuals
{
    using namespace OloEngine;

    namespace
    {
        using LiftBoarding::Ease;
        using LiftBoarding::MixAngle;
        using LiftBoarding::Unit;

        constexpr f32 kPi = std::numbers::pi_v<f32>;

        // ── Look only: nothing here reaches the simulation ──
        constexpr f32 kRoadStep = 4.0f;
        constexpr f32 kDriveStep = 2.0f;
        constexpr f32 kWayStep = 3.0f;
        constexpr f32 kRoadRise = 0.14f; // packed snow over the ground
        // Half the road: where the coaches drive, and the track on to the village.
        constexpr f32 kHalfRoad = 3.0f;
        constexpr f32 kHalfTrack = 2.1f;
        constexpr f32 kLane = 1.5f;
        // The turning circle's radius, and where a coach leaves the road for it.
        constexpr f32 kTurn = 11.0f;
        constexpr f32 kTurnFrom = 30.0f;
        constexpr f32 kTurnGround = 15.0f;
        // The gallery at the edge of the map: open at one end, with a dark partition a whole
        // coach fits behind.
        constexpr f32 kGallery = 44.0f;
        constexpr f32 kPartition = 20.0f;
        constexpr f32 kHiddenAt = 8.0f; // along the coaches' way: where one waits behind it
        constexpr f32 kHalfCoach = 4.3f;
        // Coaches of one run, one behind the other. More than this are not drawn: their
        // passengers share these.
        constexpr f32 kConvoyGap = 11.0f;
        constexpr u32 kMostCoaches = 12;
        constexpr f32 kBrakeSeconds = 10.0f;
        // The door, from the coach's middle: on its right, behind the front wheel.
        constexpr f32 kDoorForward = 2.1f;
        constexpr f32 kDoorOutside = 1.75f;
        constexpr f32 kDoorInside = 0.5f;
        // People waiting stand within this of the platform's middle, and by the office's door.
        constexpr f32 kPlatform = 6.0f;
        constexpr f32 kByTheOffice = 2.2f;
        constexpr f32 kStroll = 1.5f; // metres a second over a few steps
        // Boarding begins this long after the coach stopped, spread over this long, and ends
        // this long before it leaves.
        constexpr f64 kBoardFrom = 75.0;
        constexpr f64 kBoardSpread = 100.0;
        constexpr f64 kBoardUntil = 14.0;
        // A way begins and ends at a person's own place, joined to the common line over this.
        constexpr f32 kJoin = 14.0f;
        constexpr f32 kAbreast = 1.2f;
        // Walkers keep this far from the middle of the coaches' road.
        constexpr f32 kRoadside = 4.4f;
        // Inside a house nobody is drawn.
        constexpr f32 kIndoors = 4.0f;
        constexpr f32 kDoorstep = 8.0f;

        [[nodiscard]] glm::vec2 Metres(Arrival::Point point)
        {
            return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f;
        }

        [[nodiscard]] f32 YawOf(const glm::vec3& direction)
        {
            return std::atan2(direction.x, direction.z);
        }

        // The skier's local +X: to the left of the way it looks.
        [[nodiscard]] glm::vec3 LeftOf(const glm::vec3& forward)
        {
            const glm::vec2 flat(forward.x, forward.z);
            const f32 length = glm::length(flat);
            return length > 1e-6f ? glm::vec3(flat.y / length, 0.0f, -flat.x / length) : glm::vec3(1.0f, 0.0f, 0.0f);
        }

        [[nodiscard]] glm::vec3 Heading(f32 yaw)
        {
            return { std::sin(yaw), 0.0f, std::cos(yaw) };
        }

        using GroundAt = std::function<f32(glm::vec2)>;

        // Corners rounded (Chaikin, ends kept), then one point every `step` metres.
        [[nodiscard]] TArray<glm::vec2> Rounded(TArray<glm::vec2> line, u32 passes, f32 step)
        {
            for (u32 pass = 0; pass < passes && line.Num() > 2; ++pass)
            {
                TArray<glm::vec2> next;
                next.Reserve(2 * line.Num());
                next.Add(line[0]);
                for (i32 i = 0; i + 1 < line.Num(); ++i)
                {
                    if (i > 0)
                        next.Add(glm::mix(line[i], line[i + 1], 0.25f));
                    if (i + 2 < line.Num())
                        next.Add(glm::mix(line[i], line[i + 1], 0.75f));
                }
                next.Add(line.Last());
                line = std::move(next);
            }
            TArray<glm::vec2> out;
            if (line.IsEmpty())
                return out;
            out.Add(line[0]);
            f32 left = step;
            for (i32 i = 1; i < line.Num(); ++i)
            {
                const f32 span = glm::distance(line[i - 1], line[i]);
                f32 done = 0.0f;
                while (span - done >= left)
                {
                    done += left;
                    out.Add(glm::mix(line[i - 1], line[i], done / span));
                    left = step;
                }
                left -= span - done;
            }
            if (glm::distance(out.Last(), line.Last()) > 0.1f * step)
                out.Add(line.Last());
            else
                out.Last() = line.Last();
            return out;
        }

        [[nodiscard]] Track Laid(const TArray<glm::vec2>& line, const GroundAt& ground)
        {
            Track track;
            for (const glm::vec2 point : line)
                track.Add({ point.x, ground(point), point.y });
            return track;
        }

        [[nodiscard]] f32 NearestAlong(const Track& track, glm::vec2 point, f32 from = 0.0f)
        {
            f32 best = 0.0f, least = std::numeric_limits<f32>::max();
            for (i32 i = 0; i < track.Points.Num(); ++i)
            {
                if (track.Along[i] < from)
                    continue;
                const f32 away = glm::distance(glm::vec2(track.Points[i].x, track.Points[i].z), point);
                if (away < least)
                {
                    least = away;
                    best = track.Along[i];
                }
            }
            return best;
        }

        // Metres done after `u` of `whole` seconds along `length`, braking at the end.
        [[nodiscard]] f32 Braking(f64 u, f64 whole, f32 length)
        {
            const f64 speed = length / (whole - 0.5 * kBrakeSeconds);
            const f64 left = std::clamp(whole - u, 0.0, whole);
            return static_cast<f32>(left > kBrakeSeconds ? speed * (whole - left) : length - speed * left * left / (2.0 * kBrakeSeconds));
        }

        // How much of a point is on the made road, which is level across, and not on the open
        // ground of the turning circle: 0 there, 1 a little way out.
        [[nodiscard]] f32 OnBed(const World& world, glm::vec2 point)
        {
            return Ease((glm::distance(point, glm::vec2(world.Circle.x, world.Circle.z)) - kTurnGround) / kTurnGround);
        }

        // The snow of the road over the ground at `point`, metres, and 0 beside it; it ends over
        // `edge` metres.
        [[nodiscard]] f32 RoadRise(const World& world, const GroundAt& ground, glm::vec2 point, f32 edge)
        {
            const f32 bed = OnBed(world, point);
            f32 rise = kRoadRise * (1.0f - Ease((glm::distance(point, glm::vec2(world.Circle.x, world.Circle.z)) - kTurnGround) / edge));
            f32 nearest = std::numeric_limits<f32>::max();
            for (i32 i = 1; i < world.Road.Points.Num(); ++i)
            {
                const glm::vec3 &from = world.Road.Points[i - 1], &to = world.Road.Points[i];
                const glm::vec2 a(from.x, from.z), way = glm::vec2(to.x, to.z) - a;
                const f32 f = std::clamp(glm::dot(point - a, way) / std::max(glm::dot(way, way), 1e-6f), 0.0f, 1.0f);
                const f32 away = glm::distance(point, a + f * way) - (world.Road.Along[i] < world.StopAlong ? kHalfRoad : kHalfTrack);
                if (away >= nearest || away >= edge)
                    continue;
                nearest = away;
                const f32 over = bed * std::max(glm::mix(from.y, to.y, f) - ground(point), 0.0f) + kRoadRise;
                rise = std::max(rise, over * (1.0f - Ease(away / edge)));
            }
            return rise;
        }

        // The road is level across. On a hillside it lies on a bank, as high as the ground at
        // its upper edge, and evens out the bumps along it.
        void LevelRoad(Track& road, const GroundAt& ground)
        {
            constexpr i32 kReach = 6; // points either way
            const i32 count = road.Points.Num();
            TArray<f32> top;
            for (i32 i = 0; i < count; ++i)
            {
                const glm::vec3& at = road.Points[i];
                const glm::vec3 left = LeftOf(road.At(road.Along[i]).Forward);
                f32 highest = at.y;
                for (f32 aside = -kHalfRoad; aside <= kHalfRoad; aside += 1.0f)
                    highest = std::max(highest, ground({ at.x + left.x * aside, at.z + left.z * aside }));
                top.Add(highest);
            }
            Track level;
            for (i32 i = 0; i < count; ++i)
            {
                f32 sum = 0.0f, weight = 0.0f;
                for (i32 k = std::max(i - kReach, 0); k <= std::min(i + kReach, count - 1); ++k)
                {
                    const f32 share = static_cast<f32>(kReach + 1 - std::abs(k - i));
                    sum += share * top[k];
                    weight += share;
                }
                level.Add({ road.Points[i].x, std::max(top[i], sum / weight), road.Points[i].z });
            }
            road = std::move(level);
        }

        void LayRoad(World& world, const GroundAt& ground)
        {
            TArray<glm::vec2> middle;
            for (const Arrival::Point point : Arrival::Places::kRoad)
                middle.Add(Metres(point));
            world.Road = Laid(Rounded(std::move(middle), 2, kRoadStep), ground);
            LevelRoad(world.Road, ground);
            const glm::vec2 circle = Metres(Arrival::Places::kStop);
            world.Circle = { circle.x, ground(circle), circle.y };
            world.StopAlong = NearestAlong(world.Road, circle);

            // In on the right, round to the left, out on the right.
            const auto approach = world.Road.At(std::max(world.StopAlong - kTurnFrom, 0.0f));
            const glm::vec3 to = world.Circle - approach.Position;
            const glm::vec3 up3 = glm::normalize(glm::vec3(to.x, 0.0f, to.z));
            const glm::vec2 up(up3.x, up3.z);
            const glm::vec2 right(-up.y, up.x);
            TArray<glm::vec2> way;
            const auto lane = [&](f32 along, f32 side)
            {
                const auto at = world.Road.At(along);
                const glm::vec3 left = LeftOf(at.Forward);
                way.Add({ at.Position.x - left.x * side, at.Position.z - left.z * side });
            };
            const f32 leaves = std::max(world.StopAlong - kTurnFrom, 0.0f);
            for (f32 along = 0.0f; along < leaves; along += kRoadStep)
                lane(along, kLane);
            way.Add(circle - up * 14.0f + right * 7.5f);
            for (i32 degrees = -10; degrees <= 190; degrees += 20)
            {
                const f32 angle = glm::radians(static_cast<f32>(degrees));
                way.Add(circle + (right * std::cos(angle) + up * std::sin(angle)) * kTurn);
            }
            way.Add(circle - up * 14.0f - right * 7.5f);
            for (f32 along = leaves - 0.01f; along > 0.0f; along -= kRoadStep)
                lane(along, -kLane);
            lane(0.0f, -kLane);
            const auto drivable = [&](glm::vec2 point)
            { return ground(point) + std::max(RoadRise(world, ground, point, 0.6f), kRoadRise); };
            world.Drive = Laid(Rounded(std::move(way), 2, kDriveStep), drivable);
            const f32 half = 0.5f * world.Drive.Length();
            // The top of the circle, not the same spot on the way in or out.
            world.StandsAt = NearestAlong(world.Drive, circle + up * kTurn, half - 60.0f);
            world.StandsAt = std::min(world.StandsAt, half + 60.0f);

            const glm::vec2 platform = circle + up * (kTurn + 2.2f + kPlatform);
            world.Platform = { { platform.x, ground(platform), platform.y }, YawOf(-up3) };
            world.PlatformGrade = { (ground(platform + glm::vec2(4.0f, 0.0f)) - ground(platform - glm::vec2(4.0f, 0.0f))) / 8.0f,
                                    (ground(platform + glm::vec2(0.0f, 4.0f)) - ground(platform - glm::vec2(0.0f, 4.0f))) / 8.0f };
        }

        // ── The things that stand there ─────────────────────────────────────

        Entity Owner(Scene& scene, World& world, const std::string& name)
        {
            Entity entity = scene.CreateEntity(name);
            scene.MarkRuntimeOwned(entity);
            world.Owners.Add(static_cast<u64>(entity.GetUUID()));
            return entity;
        }

        struct MeshDraft
        {
            TArray<Vertex> Vertices;
            TArray<u32> Indices;

            void Triangle(u32 a, u32 b, u32 c)
            {
                Indices.Add(a);
                Indices.Add(b);
                Indices.Add(c);
            }
        };

        // One material, plain colour: the road is snow driven flat and gritted.
        void AddMesh(Scene& scene, World& world, const std::string& name, MeshDraft draft, const glm::vec3& origin, const glm::vec3& color, f32 roughness)
        {
            if (draft.Indices.IsEmpty())
                return;
            for (Vertex& vertex : draft.Vertices)
                vertex.Normal = glm::vec3(0.0f);
            for (i32 i = 0; i + 2 < draft.Indices.Num(); i += 3)
            {
                auto& a = draft.Vertices[static_cast<i32>(draft.Indices[i])];
                auto& b = draft.Vertices[static_cast<i32>(draft.Indices[i + 1])];
                auto& c = draft.Vertices[static_cast<i32>(draft.Indices[i + 2])];
                const glm::vec3 normal = glm::cross(b.Position - a.Position, c.Position - a.Position);
                a.Normal += normal;
                b.Normal += normal;
                c.Normal += normal;
            }
            for (Vertex& vertex : draft.Vertices)
            {
                const f32 length = glm::length(vertex.Normal);
                vertex.Normal = length > 1e-8f ? vertex.Normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
            }
            Submesh whole;
            whole.m_IndexCount = static_cast<u32>(draft.Indices.Num());
            whole.m_VertexCount = static_cast<u32>(draft.Vertices.Num());
            auto mesh = Ref<MeshSource>::Create(std::move(draft.Vertices), std::move(draft.Indices));
            mesh->AddSubmesh(whole);
            mesh->Build();
            Entity entity = Owner(scene, world, name);
            entity.GetComponent<TransformComponent>().Translation = scene.AbsoluteToRebased(origin);
            entity.AddComponent<MeshComponent>(mesh);
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(color, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(roughness);
        }

        // Dark enough to be found from the highest camera.
        constexpr glm::vec3 kDriven{ 0.46f, 0.44f, 0.42f };
        constexpr glm::vec3 kTyres{ 0.25f, 0.24f, 0.23f };
        constexpr f32 kWheels = 1.0f;     // from a coach's middle
        constexpr f32 kHalfTyres = 0.25f; // of what they leave
        constexpr glm::vec3 kBank{ 0.86f, 0.89f, 0.94f };

        void BuildRoad(Scene& scene, World& world, const GroundAt& ground)
        {
            constexpr i32 kChunk = 60; // points: 240 m
            const auto& road = world.Road;
            for (i32 first = 0, last = 0; first + 1 < road.Points.Num(); first = last)
            {
                // A piece ends where the road changes: around the turning circle and at the stop.
                last = std::min(first + kChunk, road.Points.Num() - 1);
                for (const f32 change : { world.StopAlong - kTurnFrom, world.StopAlong, world.StopAlong + kTurnFrom })
                {
                    if (road.Along[first] < change)
                        last = std::min(last, static_cast<i32>(std::lower_bound(road.Along.begin(), road.Along.end(), change) - road.Along.begin()));
                }
                const f32 middle = 0.5f * (road.Along[first] + road.Along[last]);
                const glm::vec3 origin = road.Points[first];
                MeshDraft surface, tyres, banks;
                // A profile is metres to the left and metres over the road, or over the ground.
                const auto strip = [&](MeshDraft& draft, std::span<const glm::vec3> profile)
                {
                    const auto columns = static_cast<u32>(profile.size());
                    const auto base = static_cast<u32>(draft.Vertices.Num());
                    for (i32 i = first; i <= last; ++i)
                    {
                        const auto at = road.At(road.Along[i]);
                        const glm::vec3 left = LeftOf(at.Forward);
                        for (u32 j = 0; j < columns; ++j)
                        {
                            const glm::vec3 point = at.Position + left * profile[j].x;
                            const f32 under = ground({ point.x, point.z });
                            const f32 bed = profile[j].z * OnBed(world, { point.x, point.z });
                            // Below the turning circle, not as high as it: the two would flicker.
                            const bool below = glm::distance(glm::vec2(point.x, point.z), glm::vec2(world.Circle.x, world.Circle.z)) < kTurnGround;
                            const f32 height = under + bed * (at.Position.y - under) + profile[j].y - (below ? 0.1f : 0.0f);
                            draft.Vertices.Add(Vertex{ glm::vec3(point.x, height, point.z) - origin, {}, { road.Along[i] * 0.25f, profile[j].x * 0.25f } });
                        }
                    }
                    for (u32 i = 0; i < static_cast<u32>(last - first); ++i)
                    {
                        for (u32 j = 0; j + 1 < columns; ++j)
                        {
                            const u32 here = base + i * columns + j;
                            draft.Triangle(here, here + columns, here + 1);
                            draft.Triangle(here + columns, here + columns + 1, here + 1);
                        }
                    }
                };
                const bool lower = middle < world.StopAlong;
                const f32 half = lower ? kHalfRoad : kHalfTrack;
                const f32 high = lower ? 0.55f : 0.35f;
                // Side by side and not one over the other, which would flicker from far away: a lane each way
                // where the coaches drive, one for both on the way to the village.
                f32 edge = -half;
                const auto band = [&](MeshDraft& draft, f32 to)
                {
                    strip(draft, std::array{ glm::vec3(edge, kRoadRise, 1.0f), glm::vec3(to, kRoadRise, 1.0f) });
                    edge = to;
                };
                for (const f32 lane : lower ? std::initializer_list<f32>{ -kLane, kLane } : std::initializer_list<f32>{ 0.0f })
                {
                    for (const f32 wheel : { lane - kWheels, lane + kWheels })
                    {
                        band(surface, wheel - kHalfTyres);
                        band(tyres, wheel + kHalfTyres);
                    }
                }
                band(surface, half);
                // No banks where the coaches turn and people cross.
                if (std::abs(middle - world.StopAlong) > kTurnFrom)
                {
                    strip(banks, std::array{ glm::vec3(-half - 2.6f, -0.5f, 0.0f), glm::vec3(-half - 0.6f, high, 1.0f), glm::vec3(-half, kRoadRise - 0.02f, 1.0f) });
                    strip(banks, std::array{ glm::vec3(half, kRoadRise - 0.02f, 1.0f), glm::vec3(half + 0.6f, high, 1.0f), glm::vec3(half + 2.6f, -0.5f, 0.0f) });
                }
                AddMesh(scene, world, "Valley road", std::move(surface), origin, kDriven, 0.82f);
                AddMesh(scene, world, "Valley road tyre tracks", std::move(tyres), origin, kTyres, 0.75f);
                AddMesh(scene, world, "Valley road banks", std::move(banks), origin, kBank, 0.9f);
            }

            // The turning circle, out to the platform.
            MeshDraft disc;
            constexpr u32 kSpokes = 32;
            constexpr std::array<f32, 7> kRings{ 5.0f, kTurn - kWheels - kHalfTyres, kTurn - kWheels + kHalfTyres, kTurn + kWheels - kHalfTyres, kTurn + kWheels + kHalfTyres,
                                                 kTurnGround, kTurnGround + 1.0f };
            disc.Vertices.Add(Vertex{ { 0.0f, kRoadRise, 0.0f }, {}, {} });
            for (const f32 radius : kRings)
            {
                for (u32 i = 0; i < kSpokes; ++i)
                {
                    const f32 angle = 2.0f * kPi * static_cast<f32>(i) / static_cast<f32>(kSpokes);
                    const glm::vec2 offset(std::sin(angle) * radius, std::cos(angle) * radius);
                    const f32 rise = radius > kTurnGround ? -0.3f : kRoadRise;
                    const f32 height = ground(glm::vec2(world.Circle.x, world.Circle.z) + offset) + rise - world.Circle.y;
                    disc.Vertices.Add(Vertex{ { offset.x, height, offset.y }, {}, offset * 0.25f });
                }
            }
            MeshDraft tyres;
            tyres.Vertices = disc.Vertices;
            for (u32 i = 0; i < kSpokes; ++i)
            {
                const u32 next = (i + 1) % kSpokes;
                disc.Triangle(0, 1 + i, 1 + next);
                for (u32 ring = 0; ring + 1 < kRings.size(); ++ring)
                {
                    const u32 inner = 1 + ring * kSpokes, outer = inner + kSpokes;
                    MeshDraft& draft = ring == 1 || ring == 3 ? tyres : disc;
                    draft.Triangle(inner + i, outer + i, inner + next);
                    draft.Triangle(outer + i, outer + next, inner + next);
                }
            }
            AddMesh(scene, world, "Coach stop", std::move(disc), world.Circle, kDriven, 0.82f);
            AddMesh(scene, world, "Coach stop tyre tracks", std::move(tyres), world.Circle, kTyres, 0.75f);
        }

        // The village's models, by their registry handles (Tools/ArtPipeline/register_assets.py).
        struct Model
        {
            std::string_view Path;
            u64 Asset;
        };
        constexpr std::array<Model, 5> kModels = { {
            { "Models/Buildings/Farmhouse/FarmhouseLogSnow.gltf", 2730325488423193925ull },
            { "Models/Buildings/Farmhouse/FarmhouseRenderedSnow.gltf", 12636026211223771839ull },
            { "Models/Buildings/Farmhouse/FarmhouseBarnSnow.gltf", 5358576385153913588ull },
            { "Models/Buildings/Gasthof/GasthofSnow.gltf", 7535044992156317765ull },
            { "Models/Buildings/Church/ChurchSnow.gltf", 5864991036369394200ull },
        } };
        constexpr sizet kGasthof = 3;
        constexpr sizet kChurch = 4;

        void BuildVillage(Scene& scene, World& world, const GroundAt& ground)
        {
            if (!Project::HasAssetManager())
                return;
            const auto place = [&](const Arrival::Places::House& house, sizet model, glm::vec2 half)
            {
                const auto source = AssetManager::GetAsset<MeshSource>(AssetHandle(kModels[model].Asset));
                if (!source)
                {
                    OLO_CORE_ERROR("[Kestrel] The village's '{}' did not load; it is not drawn", kModels[model].Path);
                    return;
                }
                const f32 yaw = static_cast<f32>(house.Yaw) * 0.001f;
                const glm::vec2 at = Metres(house.At);
                const glm::vec3 forward = Heading(yaw), left = LeftOf(forward);
                // On its lowest corner: a house stands in the hill, not on stilts.
                f32 height = ground(at);
                for (const glm::vec2 corner : { glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1) })
                    height = std::min(height, ground(at + glm::vec2(left.x, left.z) * (corner.x * half.x) + glm::vec2(forward.x, forward.z) * (corner.y * half.y)));
                Entity entity = Owner(scene, world, "Village house");
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = scene.AbsoluteToRebased({ at.x, height + 0.05f, at.y });
                transform.SetRotationEuler({ 0.0f, yaw, 0.0f });
                entity.AddComponent<MeshComponent>(source);
                Construction::ShareLods(scene, entity, source);
            };
            // The inn is the house nearest to where the road comes through.
            sizet inn = 0;
            f32 least = std::numeric_limits<f32>::max();
            for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
            {
                if (const f32 away = glm::distance(Metres(Arrival::Places::kHouses[i].At), Metres(Arrival::Places::kGate)); away < least)
                {
                    least = away;
                    inn = i;
                }
            }
            for (sizet i = 0; i < Arrival::Places::kHouses.size(); ++i)
                place(Arrival::Places::kHouses[i], i == inn ? kGasthof : i % 3, i == inn ? glm::vec2(7.5f, 6.5f) : glm::vec2(4.5f, 5.5f));
            place(Arrival::Places::kChurch, kChurch, { 5.3f, 11.0f });
        }

        struct Box
        {
            glm::vec3 Center;
            glm::vec3 Size;
            glm::vec3 Color;
        };

        constexpr glm::vec3 kYellow{ 0.86f, 0.60f, 0.10f };
        constexpr glm::vec3 kBlack{ 0.03f, 0.03f, 0.035f };
        constexpr glm::vec3 kWood{ 0.13f, 0.075f, 0.028f };

        // The stand-in for the post coach (#2147): its size, its axles and its door's side.
        // +Z drives, +X is its left. The last box is the load on the roof.
        // The coach and the rescue sled (#2147), by their registry handles.
        enum Part : u8
        {
            CoachBody,
            CoachDoor,
            CoachWheelFront,
            CoachWheelRear,
            CoachLoad,
            RescueSled
        };
        constexpr std::array<Model, 6> kMovers = { {
            { "Models/Vehicles/PostCoach/PostCoachBody.gltf", 13892574474432130788ull },
            { "Models/Vehicles/PostCoach/PostCoachDoor.gltf", 7668413478961679508ull },
            { "Models/Vehicles/PostCoach/PostCoachWheelFront.gltf", 13958069003460486667ull },
            { "Models/Vehicles/PostCoach/PostCoachWheelRear.gltf", 6107258561257032077ull },
            { "Models/Vehicles/PostCoach/PostCoachLoad.gltf", 4852507153988047519ull },
            { "Models/Props/RescueSled/RescueSled.gltf", 6834447783753753797ull },
        } };
        // Where they are on it (Models/Vehicles/PostCoach/README.md). The load comes last: an empty roof has none.
        constexpr std::array<std::pair<Part, glm::vec3>, 7> kCoachParts = { {
            { CoachBody, { 0.0f, 0.0f, 0.0f } },
            { CoachDoor, { -1.046f, 0.640f, 2.092f } },
            { CoachWheelFront, { 0.985f, 0.442f, 3.110f } },
            { CoachWheelFront, { -0.985f, 0.442f, 3.110f } },
            { CoachWheelRear, { 1.030f, 0.442f, -1.620f } },
            { CoachWheelRear, { -1.030f, 0.442f, -1.620f } },
            { CoachLoad, { 0.0f, 2.862f, -1.430f } },
        } };
        constexpr f32 kWheelRadius = 0.470f;
        constexpr f32 kDoorOpens = 1.6f; // radians about its front edge

        [[nodiscard]] InstanceData BoxAt(u64 id, const glm::mat4& frame, const Box& box)
        {
            return MakeRopeInstance(id, frame * glm::scale(glm::translate(glm::mat4(1.0f), box.Center), box.Size), glm::vec4(box.Color, 1.0f));
        }

        [[nodiscard]] glm::mat4 FrameOf(const glm::vec3& at, f32 yaw, f32 pitch)
        {
            const auto turned = glm::rotate(glm::translate(glm::mat4(1.0f), at), yaw, glm::vec3(0.0f, 1.0f, 0.0f));
            return glm::rotate(turned, -pitch, glm::vec3(1.0f, 0.0f, 0.0f));
        }

        // One batch for each material of each part, empty until a coach or a sled is on the map. Their
        // instances carry the place themselves: an entity moved here would be drawn where it was a frame ago.
        void BuildMovers(Scene& scene, World& world)
        {
            if (!Project::HasAssetManager())
                return;
            for (sizet part = 0; part < kMovers.size(); ++part)
            {
                const auto model = AssetManager::GetAsset<MeshSource>(AssetHandle(kMovers[part].Asset));
                if (!model)
                {
                    OLO_CORE_ERROR("[Kestrel] The valley's '{}' did not load; it is not drawn", kMovers[part].Path);
                    continue;
                }
                const auto& all = model->GetVertices();
                const auto& order = model->GetIndices();
                for (i32 piece = 0; piece < model->GetSubmeshes().Num(); ++piece)
                {
                    const auto& submesh = model->GetSubmeshes()[piece];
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
                    Entity owner = Owner(scene, world, "Valley traffic");
                    auto& batch = owner.AddComponent<InstancedMeshComponent>();
                    batch.UseGPUSceneHistory = true;
                    batch.MeshSource = mesh;
                    batch.OverrideMaterial = model->GetImportedMaterialForSubmesh(static_cast<u32>(piece));
                    world.Movers.Add({ static_cast<u64>(owner.GetUUID()), static_cast<u32>(part) });
                }
            }
        }

        // The gallery and the stop's sign and bench: boxes until their models are there.
        void BuildBoxes(Scene& scene, World& world, const GroundAt& ground)
        {
            Entity owner = Owner(scene, world, "Valley stop");
            auto& batch = owner.AddComponent<InstancedMeshComponent>();
            batch.UseGPUSceneHistory = true;
            batch.CastShadows = true;
            batch.MeshSource = MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource();
            const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
            const auto add = [&](const glm::mat4& frame, const Box& box)
            { batch.Instances.Add(BoxAt(static_cast<u64>(batch.Instances.Num() + 1), frame, box)); };

            const auto middle = world.Road.At(0.5f * kGallery);
            const f32 pitch = std::asin(std::clamp(middle.Forward.y, -1.0f, 1.0f));
            const auto gallery = FrameOf(middle.Position - origin, YawOf(middle.Forward), pitch);
            constexpr f32 half = 0.5f * kGallery;
            add(gallery, { { 4.4f, 1.6f, 0.0f }, { 0.4f, 7.2f, kGallery }, kWood });
            add(gallery, { { -4.4f, 1.6f, 0.0f }, { 0.4f, 7.2f, kGallery }, kWood });
            add(gallery, { { 0.0f, 5.3f, 0.0f }, { 10.4f, 0.4f, kGallery + 1.6f }, kWood });
            add(gallery, { { 0.0f, 5.75f, 0.0f }, { 10.0f, 0.5f, kGallery + 1.2f }, kBank });
            add(gallery, { { 0.0f, 1.6f, -half + 0.2f }, { 9.2f, 7.2f, 0.4f }, kWood });
            add(gallery, { { 0.0f, 1.6f, -half + kPartition }, { 8.6f, 7.2f, 0.1f }, kBlack });

            // Beside the platform, out of the way of the coach.
            const glm::vec3 side = LeftOf(Heading(world.Platform.Yaw));
            const auto stands = [&](f32 across, f32 back)
            {
                const glm::vec3 at = world.Platform.Position + side * across - Heading(world.Platform.Yaw) * back;
                return FrameOf(glm::vec3(at.x, ground({ at.x, at.z }), at.z) - origin, world.Platform.Yaw, 0.0f);
            };
            const auto sign = stands(7.6f, -3.0f);
            add(sign, { { 0.0f, 1.3f, 0.0f }, { 0.09f, 2.6f, 0.09f }, kBlack });
            add(sign, { { 0.0f, 2.5f, 0.0f }, { 0.62f, 0.62f, 0.05f }, kYellow });
            const auto bench = stands(-8.2f, 2.0f);
            add(bench, { { 0.0f, 0.45f, 0.0f }, { 2.0f, 0.07f, 0.42f }, kWood });
            add(bench, { { 0.8f, 0.2f, 0.0f }, { 0.1f, 0.45f, 0.36f }, kWood });
            add(bench, { { -0.8f, 0.2f, 0.0f }, { 0.1f, 0.45f, 0.36f }, kWood });
        }

        void Clear(Scene& scene, World& world)
        {
            for (const u64 id : world.Owners)
            {
                if (auto owner = scene.TryGetEntityWithUUID(UUID(id)))
                    scene.DestroyEntity(*owner);
            }
            world.Owners.Reset();
            world.Movers.Reset();
            world.Built = false;
        }

        // ── People ──────────────────────────────────────────────────────────

        // How the ground lies along a way, level across it.
        [[nodiscard]] glm::vec3 UpOf(const glm::vec3& forward)
        {
            return glm::normalize(glm::cross(forward, LeftOf(forward)));
        }

        [[nodiscard]] Spot PlatformSpot(const World& world, u64 guest)
        {
            const f32 radius = kPlatform * std::sqrt(Unit(guest, 41));
            const f32 angle = 2.0f * kPi * Unit(guest, 42);
            const glm::vec2 offset(std::sin(angle) * radius, std::cos(angle) * radius);
            const glm::vec3& middle = world.Platform.Position;
            const f32 out = glm::length(glm::vec2(middle.x + offset.x - world.Circle.x, middle.z + offset.y - world.Circle.z));
            const f32 rise = kRoadRise * (1.0f - Ease((out - kTurnGround) / 0.6f));
            return { { middle.x + offset.x, middle.y + glm::dot(offset, world.PlatformGrade) + rise, middle.z + offset.y },
                     world.Platform.Yaw + 1.6f * (Unit(guest, 43) - 0.5f) };
        }

        [[nodiscard]] Spot OfficeSpot(const World& world, u64 place, u64 guest)
        {
            const auto known = world.Points.find(place);
            const glm::vec2 at = Metres(Arrival::Unpack(place));
            const f32 angle = 2.0f * kPi * Unit(guest, 44);
            const f32 radius = kByTheOffice * std::sqrt(Unit(guest, 45));
            return { { at.x + std::sin(angle) * radius, known != world.Points.end() ? known->second : 0.0f, at.y + std::cos(angle) * radius },
                     angle + kPi };
        }

        [[nodiscard]] const Arrival::Places::House* HouseAt(u64 place)
        {
            const auto at = Arrival::Unpack(place);
            const auto found = std::ranges::find(Arrival::Places::kHouses, at, &Arrival::Places::House::At);
            return found != Arrival::Places::kHouses.end() ? &*found : nullptr;
        }

        constexpr u64 kStopPlace = Arrival::Pack(Arrival::Places::kStop);

        // Beside a coach's door: outside it, or on its step.
        [[nodiscard]] glm::vec3 DoorOf(const Coach& coach, f32 out)
        {
            const glm::vec3 forward = Heading(coach.At.Yaw);
            return coach.At.Position + forward * kDoorForward - LeftOf(forward) * out;
        }

        // The coach this guest rides in: one of its run's, the same whenever it is asked for.
        [[nodiscard]] const Coach* CoachOf(std::span<const Coach> coaches, u64 run, u64 guest)
        {
            const auto count = static_cast<u64>(std::ranges::count(coaches, run, &Coach::Run));
            const auto found = std::ranges::find_if(coaches, [&](const Coach& coach)
                                                    { return coach.Run == run && coach.Index == guest % count; });
            return found != coaches.end() ? &*found : nullptr;
        }

        // A few steps at `pace` metres a second: more only from the last coach of a long row.
        [[nodiscard]] Figure Stroll(const glm::vec3& from, const Spot& to, f64 seconds, f64 pace)
        {
            const glm::vec3 way = to.Position - from;
            const f32 length = glm::length(glm::vec2(way.x, way.z));
            const f32 done = std::min(static_cast<f32>(std::max(seconds, 0.0) * pace), length);
            if (done >= length)
                return { to, Look::Stand };
            Figure figure{ { from + way * (done / length), YawOf(way) }, Look::Walk, done };
            figure.At.Yaw = MixAngle(to.Yaw, figure.At.Yaw, Ease((length - done) / 0.8f));
            return figure;
        }
    } // namespace

    void Track::Add(const glm::vec3& point)
    {
        Along.Add(Points.IsEmpty() ? 0.0f : Along.Last() + glm::distance(Points.Last(), point));
        Points.Add(point);
    }

    Track::Place Track::At(f32 distance) const
    {
        const i32 count = Points.Num();
        if (count == 0)
            return {};
        if (count == 1)
            return { Points[0], { 0.0f, 0.0f, 1.0f } };
        distance = std::clamp(distance, 0.0f, Along.Last());
        const f32* first = Along.GetData();
        const i32 next = std::clamp(static_cast<i32>(std::upper_bound(first, first + count, distance) - first), 1, count - 1);
        const f32 span = Along[next] - Along[next - 1];
        const f32 f = span > 0.0f ? (distance - Along[next - 1]) / span : 0.0f;
        const glm::vec3 delta = Points[next] - Points[next - 1];
        return { glm::mix(Points[next - 1], Points[next], f), glm::dot(delta, delta) > 1e-8f ? glm::normalize(delta) : glm::vec3(0.0f, 0.0f, 1.0f) };
    }

    void PlaceCoaches(const World& world, const KestrelGuestsComponent* guests, const CalendarConfig& config, f64 now, TArray<Coach>& out,
                      std::span<const Guests::CoachRun> ahead)
    {
        out.Reset();
        if (!world.Valley || world.Drive.Points.Num() < 2 || now < 0.0)
            return;
        const auto second = static_cast<u64>(now);
        const f32 length = world.Drive.Length();
        const f32 last = length - kHiddenAt;
        for (const Arrival::Run& run : Arrival::RunsOf(second - second % kSecondsPerDay, config))
        {
            if (static_cast<f64>(run.Enters()) > now || static_cast<f64>(run.Gone()) <= now)
                continue;
            const Guests::CoachRun* known = nullptr;
            if (guests)
            {
                const auto found = std::ranges::find(guests->Coaches, run.At, &Guests::CoachRun::At);
                known = found != guests->Coaches.end() ? &*found : nullptr;
            }
            const Guests::CoachRun* forecast = nullptr;
            if (!ahead.empty())
            {
                const auto found = std::ranges::find(ahead, run.At, &Guests::CoachRun::At);
                forecast = found != ahead.end() ? &*found : nullptr;
            }
            const f64 stops = static_cast<f64>(run.At), leaves = static_cast<f64>(run.Leaves);
            f32 front = world.StandsAt;
            if (now < stops)
                front = kHiddenAt + Braking(now - static_cast<f64>(run.Enters()), Arrival::Tuning::kRideSeconds, world.StandsAt - kHiddenAt);
            else if (now >= leaves)
            {
                // The way out is the way in, seen backwards: away from standing still.
                const f32 out2 = last - world.StandsAt;
                front = last - Braking(Arrival::Tuning::kRideSeconds - std::min(now - leaves, static_cast<f64>(Arrival::Tuning::kRideSeconds)),
                                       Arrival::Tuning::kRideSeconds, out2);
                if (now - leaves > static_cast<f64>(Arrival::Tuning::kRideSeconds))
                    front += static_cast<f32>(now - leaves - Arrival::Tuning::kRideSeconds) * out2 / static_cast<f32>(Arrival::Tuning::kRideSeconds);
            }
            const u32 incoming = std::max(known ? known->In : 0u, forecast ? forecast->In : 0u);
            const u32 outgoing = std::max(known ? known->Out : 0u, forecast ? forecast->Out : 0u);
            const bool inSkis = incoming > 0 && now < stops + Arrival::Tuning::kAlightSeconds + 0.5 * Arrival::Tuning::kSkisSeconds;
            const bool outSkis = outgoing > 0 && now >= leaves - 30.0;
            u32 coaches = known ? known->Coaches : 0u;
            if (coaches == 0 && forecast)
                coaches = forecast->Coaches;
            // The tick it enters in has not run yet, and will send as many as this.
            if (coaches == 0 && guests && static_cast<f64>(run.Enters() + config.TickSeconds) > now)
                coaches = Guests::CoachesNeeded(*guests, config, run);
            if (coaches == 0 && incoming > 0)
                coaches = (incoming + Arrival::Tuning::kCoachSeats - 1) / Arrival::Tuning::kCoachSeats;
            const u32 count = std::clamp(coaches, 1u, kMostCoaches);
            for (u32 i = 0; i < count; ++i)
            {
                const f32 along = std::clamp(front - static_cast<f32>(i) * kConvoyGap, kHiddenAt, last);
                const glm::vec3 ahead = world.Drive.At(along + 2.4f).Position;
                const glm::vec3 behind = world.Drive.At(along - 2.4f).Position;
                const glm::vec3 axis = ahead - behind;
                Coach coach;
                coach.Run = run.At;
                coach.Index = i;
                coach.At = { 0.5f * (ahead + behind), YawOf(axis) };
                coach.Pitch = std::atan2(axis.y, glm::length(glm::vec2(axis.x, axis.z)));
                coach.Loaded = inSkis || outSkis;
                coach.Along = along;
                // It stands, and nobody is inside its door any more when it closes.
                coach.Door = Ease(static_cast<f32>(now - stops - 1.0) / 1.5f) * Ease(static_cast<f32>(leaves - 0.2 - now) / 1.5f);
                coach.Hidden = std::min(along, length - along) + kHalfCoach < kPartition;
                out.Add(coach);
            }
        }
    }

    std::optional<Figure> Person(const World& world, const Guests::Guest& guest, f64 now, const Seen& seen)
    {
        using Guests::Activity;
        using Guests::Errand;
        if (!world.Valley || guest.Act == Activity::Travelling || now < static_cast<f64>(guest.Since))
            return std::nullopt;
        const f64 since = static_cast<f64>(guest.Since), until = static_cast<f64>(guest.WakeAt);
        // What is known only from the end of a tick begins then, and still ends in its second.
        const f64 begin = seen.AtOnce ? since : std::clamp(seen.From, since, until);
        const f64 passed = std::max(now - begin, 0.0);
        switch (guest.About)
        {
            case Errand::Skis:
            {
                const Spot spot = PlatformSpot(world, guest.Id);
                // The last run to stop before it got out.
                u64 run = 0;
                for (const Coach& coach : seen.Coaches)
                    run = coach.Run <= guest.Since ? std::max(run, coach.Run) : run;
                const Coach* coach = CoachOf(seen.Coaches, run, guest.Id);
                if (!coach)
                    return Figure{ spot };
                if (now < begin)
                    return std::nullopt; // still inside
                const glm::vec3 door = DoorOf(*coach, kDoorInside);
                const f64 time = std::max(0.75 * (until - begin), 1.0);
                return Stroll(door, spot, passed, std::max<f64>(kStroll, glm::distance(door, spot.Position) / time));
            }
            case Errand::Paying:
                return Figure{ OfficeSpot(world, guest.Where, guest.Id) };
            case Errand::Opening:
                return seen.Station ? std::optional(Figure{ *seen.Station }) : std::nullopt;
            case Errand::Coach:
            {
                const Spot spot = PlatformSpot(world, guest.Id);
                const Coach* coach = CoachOf(seen.Coaches, guest.Destination, guest.Id);
                const auto run = coach ? Arrival::RunAt(guest.Destination, seen.Calendar) : std::nullopt;
                if (!run || now < static_cast<f64>(run->At))
                    return Figure{ spot };
                const f64 leaves = static_cast<f64>(run->Leaves);
                const glm::vec3 step = DoorOf(*coach, kDoorInside);
                const f64 length = glm::distance(step, spot.Position);
                const f64 turn = static_cast<f64>(run->At) + kBoardFrom + kBoardSpread * Unit(guest.Id, 46);
                const f64 latest = leaves - std::max(kBoardUntil, length / kStroll + 3.0);
                const f64 boards = std::max(begin, std::min(turn, latest)); // not before it is there
                if (now < boards)
                    return Figure{ spot };
                // In its seat before the coach moves, however late it came.
                const f64 pace = std::max<f64>(kStroll, length / std::max(leaves - 2.0 - boards, 1.0));
                if (now >= boards + length / pace)
                    return std::nullopt; // inside
                return Stroll(spot.Position, { step, coach->At.Yaw + 0.5f * kPi }, now - boards, pace);
            }
            case Errand::Office:
            case Errand::Station:
            case Errand::Home:
                break;
            case Errand::None:
            case Errand::Count:
                return std::nullopt;
        }

        const auto way = world.Ways.find({ guest.Where, guest.Destination });
        if (way == world.Ways.end() || way->second.Points.Num() < 2)
            return std::nullopt;
        const Track& track = way->second;
        const f32 length = track.Length();
        const f32 share = static_cast<f32>(std::clamp((now - begin) / std::max(until - begin, 1.0), 0.0, 1.0));
        const f32 distance = share * length;
        if (guest.Act == Activity::Brought)
        {
            const auto at = track.At(distance);
            // Set down where it then waits.
            const Spot end = PlatformSpot(world, guest.Id);
            const f32 w = Ease(1.0f - (length - distance) / std::min(kJoin, 0.45f * length));
            return Figure{ { glm::mix(at.Position, end.Position, w), YawOf(at.Forward) }, Look::Lie, distance, UpOf(at.Forward) };
        }
        const bool fromHouse = HouseAt(guest.Where) != nullptr, toHouse = HouseAt(guest.Destination) != nullptr;
        if ((fromHouse && distance < kIndoors) || (toHouse && length - distance < kIndoors))
            return std::nullopt;
        const auto endOf = [&](u64 place) -> std::optional<Spot>
        {
            if (HouseAt(place))
                return std::nullopt;
            if (place == kStopPlace)
                return PlatformSpot(world, guest.Id);
            const bool office = (place == guest.Where && guest.About == Errand::Station) || (place == guest.Destination && guest.About == Errand::Office);
            return office ? std::optional(OfficeSpot(world, place, guest.Id)) : seen.Station;
        };
        const auto from = endOf(guest.Where), to = endOf(guest.Destination);
        const f32 join = std::min(kJoin, 0.45f * length);
        const f32 aside = 2.0f * kAbreast * (Unit(guest.Id, 47) - 0.5f);
        const auto place = [&](f32 along)
        {
            const auto at = track.At(along);
            glm::vec3 point = at.Position + LeftOf(at.Forward) * aside;
            if (from)
                point = glm::mix(from->Position, point, Ease(along / join));
            if (to)
                point = glm::mix(to->Position, point, Ease((length - along) / join));
            return point;
        };
        Figure figure;
        figure.At.Position = place(distance);
        const glm::vec3 heading = place(std::min(distance + 0.3f, length)) - place(std::max(distance - 0.3f, 0.0f));
        figure.At.Yaw = glm::length(glm::vec2(heading.x, heading.z)) > 1e-4f ? YawOf(heading) : YawOf(track.At(distance).Forward);
        if (from)
            figure.At.Yaw = MixAngle(from->Yaw, figure.At.Yaw, Ease(distance / 1.2f));
        if (to)
            figure.At.Yaw = MixAngle(to->Yaw, figure.At.Yaw, Ease((length - distance) / 1.2f));
        figure.Pose = now > begin && now < until ? Look::Walk : Look::Stand;
        figure.Walked = distance;
        if (figure.Pose == Look::Walk)
            figure.Up = UpOf(track.At(distance).Forward);
        return figure;
    }

    namespace
    {
        // Runs `body` with the ground's heights as they are drawn, under one read of the parcel.
        bool OnGround(const Scene& scene, const std::function<void(const GroundAt&)>& body)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return false;
            const auto read = [&](const Construction::GroundHeightQuery& height)
            {
                f32 known = 0.0f;
                body([&](glm::vec2 point)
                     {
                    // The road ends at the parcel's edge: its banks reach over it.
                    known = height(glm::clamp(point, glm::vec2(-4'999.0f), glm::vec2(4'999.0f))).value_or(known);
                    return known; });
            };
            return Construction::WithDrawnHeights(scene, *site, read).Accepted;
        }
    } // namespace

    void Refresh(const Scene& scene, World& world)
    {
        const auto* site = Construction::Find(scene);
        world.Valley = Arrival::Of(site);
        if (!world.Valley)
        {
            world.GroundKey = ~0ull;
            return;
        }
        const u64 key = Construction::ReadHeightFingerprint(scene, *site);
        if (key == world.GroundKey || !OnGround(scene, [&](const GroundAt& ground)
                                                { LayRoad(world, ground); }))
            return;
        world.GroundKey = key;
        world.Built = false;
        world.Ways.clear();
        world.Points.clear();
    }

    void Build(Scene& scene, World& world)
    {
        if (!world.Valley || world.Drive.Points.IsEmpty())
        {
            if (!world.Owners.IsEmpty())
                Clear(scene, world);
            return;
        }
        if (world.Built)
            return;
        Clear(scene, world);
        world.Built = OnGround(scene, [&](const GroundAt& ground)
                               {
            BuildRoad(scene, world, ground);
            BuildBoxes(scene, world, ground);
            BuildMovers(scene, world);
            BuildVillage(scene, world, ground); });
    }

    namespace
    {
        void LayGuestWay(const Scene& scene, const KestrelConstructionComponent& site, World& world, const Guests::Guest& guest)
        {
            const bool goes = guest.Act == Guests::Activity::Walking || guest.Act == Guests::Activity::Brought;
            if (!goes && guest.About != Guests::Errand::Paying)
                return;
            const std::pair key{ guest.Where, guest.Destination };
            if (world.Points.contains(guest.Where) && (!goes || (world.Points.contains(guest.Destination) && world.Ways.contains(key))))
                return;
            const auto ground = [&](glm::vec2 point)
            { return Construction::ReadDrawnHeight(scene, site, glm::clamp(point, glm::vec2(-4'999.0f), glm::vec2(4'999.0f))).value_or(0.0f); };
            for (const u64 place : { guest.Where, goes ? guest.Destination : guest.Where })
            {
                if (!world.Points.contains(place))
                    world.Points.emplace(place, ground(Metres(Arrival::Unpack(place))));
            }
            if (!goes || world.Ways.contains(key))
                return;
            const auto clear = [&](glm::vec2 point, glm::vec2 from, glm::vec2 to)
            {
                for (const auto& record : site.Records)
                {
                    if (!record.Present || record.Kind != Construction::Kind::Building)
                        continue;
                    const glm::vec2 middle(record.Center.x, record.Center.z);
                    const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z) + 1.3f;
                    const glm::vec2 offset = point - middle;
                    const glm::vec2 inside = half - glm::abs(offset);
                    if (inside.x <= 0.0f || inside.y <= 0.0f || glm::distance(point, from) < 2.0f || glm::distance(point, to) < 2.0f)
                        continue;
                    if (inside.x < inside.y)
                        point.x += std::copysign(inside.x, offset.x);
                    else
                        point.y += std::copysign(inside.y, offset.y);
                }
                // Beside the coaches' road, not on it.
                f32 least = kRoadside;
                glm::vec2 away(0.0f);
                for (i32 i = 0; i < world.Road.Points.Num() && world.Road.Along[i] < world.StopAlong - kTurnFrom; ++i)
                {
                    const glm::vec2 offset = point - glm::vec2(world.Road.Points[i].x, world.Road.Points[i].z);
                    if (const f32 distance = glm::length(offset); distance < least)
                    {
                        least = distance;
                        const glm::vec3 left = LeftOf(world.Road.At(world.Road.Along[i]).Forward);
                        away = distance > 0.2f ? offset / distance : glm::vec2(left.x, left.z);
                    }
                }
                return point + away * (kRoadside - least);
            };
            const auto from = Arrival::Unpack(guest.Where), to = Arrival::Unpack(guest.Destination);
            const glm::vec2 begins = Metres(from), ends = Metres(to);
            TArray<glm::vec2> line;
            const auto append = [&](Arrival::Point a, Arrival::Point b)
            {
                TArray<Arrival::Point> points;
                Arrival::Way(*world.Valley, a, b, points);
                for (const auto point : points)
                    line.Add(Metres(point));
            };
            line.Add(begins);
            if (guest.Act == Guests::Activity::Brought)
            {
                line.Add(ends);
                if (guest.Destination != kStopPlace)
                    append(to, Arrival::Places::kStop);
                line.Add(Metres(Arrival::Places::kStop));
            }
            else
            {
                const auto* here = HouseAt(guest.Where);
                const auto* there = HouseAt(guest.Destination);
                const auto doorstep = [](const Arrival::Places::House& house)
                {
                    const glm::vec3 out = Heading(static_cast<f32>(house.Yaw) * 0.001f);
                    return Metres(house.At) + glm::vec2(out.x, out.z) * kDoorstep;
                };
                if (here)
                    line.Add(doorstep(*here));
                const i32 first = line.Num();
                append(from, to);
                // Through the door and not through a wall.
                for (i32 i = line.Num() - 1; i >= first; --i)
                {
                    if ((here && glm::distance(line[i], begins) < kDoorstep + 3.0f) || (there && glm::distance(line[i], ends) < kDoorstep + 3.0f))
                        line.RemoveAt(i);
                }
                if (there)
                    line.Add(doorstep(*there));
                line.Add(ends);
            }
            TArray<glm::vec2> kept;
            for (const glm::vec2 point : line)
            {
                if (kept.IsEmpty() || glm::distance(kept.Last(), point) > 0.5f)
                    kept.Add(point);
            }
            auto rounded = Rounded(std::move(kept), 2, kWayStep);
            for (i32 i = 1; i + 1 < rounded.Num(); ++i)
                rounded[i] = clear(rounded[i], begins, ends);
            world.Ways.emplace(key, Laid(rounded, [&](glm::vec2 point)
                                         { return ground(point) + RoadRise(world, ground, point, 2.5f); }));
        }
    } // namespace

    void LayWay(const Scene& scene, World& world, const Guests::Guest& guest)
    {
        const auto* site = Construction::Find(scene);
        if (!world.Valley || !site)
            return;
        if (world.WaysKey != site->Revision)
        {
            world.WaysKey = site->Revision;
            world.Ways.clear();
            world.Points.clear();
        }
        LayGuestWay(scene, *site, world, guest);
    }

    void LayWays(const Scene& scene, World& world, const KestrelGuestsComponent& guests)
    {
        const auto* site = Construction::Find(scene);
        if (!world.Valley || !site)
            return;
        // A new building stands in somebody's way: everybody goes round it.
        if (world.WaysKey != site->Revision)
        {
            world.WaysKey = site->Revision;
            world.Ways.clear();
            world.Points.clear();
        }
        for (const auto& guest : guests.Present)
            LayGuestWay(scene, *site, world, guest);
    }

    void Draw(Scene& scene, World& world, std::span<const Coach> coaches, std::span<const Sled> sleds)
    {
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        for (const Mover& mover : world.Movers)
        {
            auto owner = scene.TryGetEntityWithUUID(UUID(mover.Owner));
            if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                continue;
            auto& instances = owner->GetComponent<InstancedMeshComponent>().Instances;
            instances.Reset();
            for (const Coach& coach : coaches)
            {
                const sizet parts = coach.Hidden || mover.Part == RescueSled ? 0 : kCoachParts.size() - (coach.Loaded ? 0 : 1);
                for (sizet i = 0; i < parts; ++i)
                {
                    const auto& [part, at] = kCoachParts[i];
                    if (part != mover.Part)
                        continue;
                    glm::quat turned(1.0f, 0.0f, 0.0f, 0.0f);
                    if (part == CoachDoor)
                        turned = glm::angleAxis(kDoorOpens * coach.Door, glm::vec3(0.0f, 1.0f, 0.0f));
                    else if (part == CoachWheelFront || part == CoachWheelRear)
                    {
                        turned = glm::angleAxis(std::fmod(coach.Along / kWheelRadius, 2.0f * kPi), glm::vec3(1.0f, 0.0f, 0.0f));
                        if (at.x < 0.0f)
                            turned = turned * glm::angleAxis(kPi, glm::vec3(0.0f, 1.0f, 0.0f));
                    }
                    const auto frame = FrameOf(coach.At.Position - origin, coach.At.Yaw, coach.Pitch);
                    // Its own number, whichever other coaches come and go.
                    const u64 id = (coach.Run * 16 + coach.Index) * 16 + i + 1;
                    instances.Add(MakeRopeInstance(id, frame * glm::translate(glm::mat4(1.0f), at) * glm::mat4_cast(turned), glm::vec4(1.0f)));
                }
            }
            if (mover.Part != RescueSled)
                continue;
            for (const Sled& sled : sleds)
            {
                const glm::vec3 ahead = glm::normalize(glm::cross(LeftOf(Heading(sled.At.Yaw)), sled.Up));
                const glm::mat4 frame(glm::vec4(glm::cross(sled.Up, ahead), 0.0f), glm::vec4(sled.Up, 0.0f), glm::vec4(ahead, 0.0f), glm::vec4(sled.At.Position - origin, 1.0f));
                instances.Add(MakeRopeInstance(sled.Guest, frame, glm::vec4(1.0f)));
            }
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        for (const std::span<const Model> models : { std::span<const Model>(kModels), std::span<const Model>(kMovers) })
        {
            for (const Model& model : models)
                registry.AddPackagedContent(std::string(model.Path));
        }
    }
} // namespace Kestrel::ValleyVisuals
