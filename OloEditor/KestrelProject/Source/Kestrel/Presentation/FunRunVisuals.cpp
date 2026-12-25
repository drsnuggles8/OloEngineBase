#include "OloEnginePCH.h"

#include "Kestrel/Presentation/FunRunVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel::FunRunVisuals
{
    using namespace OloEngine;

    namespace
    {
        using LiftBoarding::Ease;
        using LiftBoarding::Unit;

        constexpr f32 kPi = std::numbers::pi_v<f32>;

        // ── Look only: nothing here reaches the simulation ──
        constexpr f32 kStep = FunRuns::Tuning::kStepCm / 100.0f;
        constexpr f32 kBedRise = 0.12f;   // packed snow over the ground
        constexpr f32 kBerm = 0.30f;      // the low edges along a straight
        constexpr f32 kPullLength = 1.9f; // from somebody walking to the sled behind
        constexpr f32 kSeat = -0.18f;     // the seated pose's origin over the bed: a sled is low
        constexpr f32 kGetUp = 40.0f;     // seconds, as in RideDown
        // The profile across the bed, metres to the left: dense where it bends.
        constexpr std::array<f32, 15> kAcross{ -4.3f, -3.4f, -2.8f, -2.3f, -1.85f, -1.3f, -0.65f, 0.0f, 0.65f, 1.3f, 1.85f, 2.3f, 2.8f, 3.4f, 4.3f };
        constexpr i32 kBedFrom = 4, kBedTo = 10; // of them, the bed

        // The bodies' models, by their registry handles (Tools/ArtPipeline/register_assets.py).
        constexpr std::string_view kSledModel = "Models/Props/WoodenSled/WoodenSledHorned.gltf";
        constexpr u64 kSledAsset = 3265934946869524292ull;
        constexpr std::string_view kHutModel = "Models/Buildings/Kiosk/KioskSnow.gltf";
        constexpr u64 kHutAsset = 11499177769838142943ull;

        [[nodiscard]] f32 YawOf(const glm::vec3& direction)
        {
            return std::atan2(direction.x, direction.z);
        }

        [[nodiscard]] glm::vec3 LeftOf(const glm::vec3& forward)
        {
            const f32 length = glm::length(glm::vec2(forward.x, forward.z));
            return length > 1e-6f ? glm::vec3(forward.z / length, 0.0f, -forward.x / length) : glm::vec3(1.0f, 0.0f, 0.0f);
        }

        [[nodiscard]] glm::vec3 Flat(const glm::vec3& way)
        {
            const f32 length = glm::length(glm::vec2(way.x, way.z));
            return length > 1e-6f ? glm::vec3(way.x / length, 0.0f, way.z / length) : glm::vec3(0.0f, 0.0f, 1.0f);
        }

        // Between two slices.
        struct Place
        {
            Track::Slice At;
            f32 Along = 0.0f;
        };
        [[nodiscard]] Place Between(const Track& track, f32 slice)
        {
            const i32 last = track.Slices.Num() - 1;
            slice = std::clamp(slice, 0.0f, static_cast<f32>(last));
            const i32 low = std::min(static_cast<i32>(slice), std::max(last - 1, 0));
            const f32 f = slice - static_cast<f32>(low);
            const auto& a = track.Slices[low];
            const auto& b = track.Slices[std::min(low + 1, last)];
            Place out;
            out.Along = slice * kStep;
            out.At.Position = glm::mix(a.Position, b.Position, f);
            out.At.Forward = glm::normalize(glm::mix(a.Forward, b.Forward, f) + glm::vec3(0.0f, 0.0f, 1e-6f));
            out.At.Path = glm::mix(a.Path, b.Path, f);
            out.At.Tilt = glm::mix(a.Tilt, b.Tilt, f);
            out.At.Outside = glm::mix(a.Outside, b.Outside, f);
            out.At.Wall = glm::mix(a.Wall, b.Wall, f);
            out.At.Wave = glm::mix(a.Wave, b.Wave, f);
            return out;
        }

        // On the bed, `across` metres to the left of its middle.
        [[nodiscard]] glm::vec3 OnBed(const Track::Slice& slice, f32 across)
        {
            return slice.Position + LeftOf(slice.Forward) * across + glm::vec3(0.0f, slice.Tilt * across + Profile(slice, across), 0.0f);
        }

        // The slice an ordinary sled is at after `share` of its ride.
        [[nodiscard]] f32 SliceAt(const Track& track, f32 share)
        {
            const f32* first = track.Passes.GetData();
            const i32 count = track.Passes.Num();
            const i32 next = std::clamp(static_cast<i32>(std::upper_bound(first, first + count, share) - first), 1, count - 1);
            const f32 span = track.Passes[next] - track.Passes[next - 1];
            return static_cast<f32>(next - 1) + (span > 0.0f ? std::clamp((share - track.Passes[next - 1]) / span, 0.0f, 1.0f) : 0.0f);
        }

        // Somebody's own place in a loose group around a point.
        [[nodiscard]] glm::vec3 InGroup(const glm::vec3& middle, const glm::vec3& forward, f32 wide, f32 deep, u64 id, u32 salt)
        {
            return middle + LeftOf(forward) * (wide * (Unit(id, salt) - 0.5f)) + Flat(forward) * (deep * (Unit(id, salt + 1) - 0.5f));
        }

        Figure Walking(const glm::vec3& from, const glm::vec3& to, f32 share, u64 id, bool pulls)
        {
            Figure figure;
            figure.Position = glm::mix(from, to, share);
            figure.Yaw = YawOf(to - from);
            figure.Pose = Look::Walk;
            figure.Walked = share * glm::distance(from, to);
            if (pulls)
            {
                const glm::vec3 way = to - from;
                const f32 flat = std::max(glm::length(glm::vec2(way.x, way.z)), 1e-3f);
                const glm::vec3 behind = figure.Position - way / flat * kPullLength;
                figure.With = Sled{ id, behind, figure.Yaw, std::atan2(way.y, flat), 0.0f };
            }
            return figure;
        }

        // On foot along the path beside the run: `share` of the way up, or down again.
        Figure OnPath(const Track& track, f32 share, bool up, u64 id, bool pulls)
        {
            const auto last = static_cast<f32>(track.Slices.Num() - 1);
            const f32 slice = (up ? 1.0f - share : share) * last;
            const auto here = Between(track, slice);
            const auto ahead = Between(track, slice + (up ? -0.6f : 0.6f));
            const auto back = Between(track, slice + (up ? 0.95f : -0.95f));
            const f32 aside = 0.7f * (Unit(id, 61) - 0.5f);
            const glm::vec3 left = LeftOf(here.At.Forward);
            Figure figure;
            figure.Position = here.At.Path + left * aside;
            figure.Yaw = YawOf(ahead.At.Path - here.At.Path);
            figure.Pose = Look::Walk;
            figure.Walked = share * last * kStep;
            if (pulls)
            {
                const glm::vec3 way = here.At.Path - back.At.Path;
                figure.With = Sled{ id, back.At.Path + left * aside, YawOf(way), std::atan2(way.y, std::max(glm::length(glm::vec2(way.x, way.z)), 1e-3f)), 0.0f };
            }
            return figure;
        }

        Entity Owner(Scene& scene, TArray<u64>& owners, const std::string& name)
        {
            Entity entity = scene.CreateEntity(name);
            scene.MarkRuntimeOwned(entity);
            owners.Add(static_cast<u64>(entity.GetUUID()));
            return entity;
        }

        void Clear(Scene& scene, TArray<u64>& owners)
        {
            for (const u64 id : owners)
            {
                if (auto entity = scene.TryGetEntityWithUUID(UUID(id)))
                    scene.DestroyEntity(*entity);
            }
            owners.Reset();
        }

        struct Draft
        {
            TArray<Vertex> Vertices;
            TArray<u32> Indices;
        };

        void AddMesh(Scene& scene, Track& track, const std::string& name, Draft draft, const glm::vec3& origin, const glm::vec3& color, f32 roughness)
        {
            if (draft.Indices.IsEmpty())
                return;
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
            Entity entity = Owner(scene, track.Owners, name);
            entity.GetComponent<TransformComponent>().Translation = scene.AbsoluteToRebased(origin);
            entity.AddComponent<MeshComponent>(mesh);
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(color, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(roughness);
        }

        void AddBox(Scene& scene, Track& track, const std::string& name, const glm::vec3& center, const glm::vec3& size, f32 yaw, const glm::vec3& color)
        {
            Entity entity = Owner(scene, track.Owners, name);
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(center);
            transform.SetRotationEuler({ 0.0f, yaw, 0.0f });
            transform.Scale = size;
            const auto cube = MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube);
            entity.AddComponent<MeshComponent>(cube->GetMeshSource()).m_Primitive = MeshPrimitive::Cube;
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(color, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.85f);
        }

        constexpr glm::vec3 kBedColor{ 0.76f, 0.84f, 0.93f };
        constexpr glm::vec3 kWallColor{ 0.88f, 0.91f, 0.96f };
        constexpr glm::vec3 kPathColor{ 0.66f, 0.67f, 0.70f };
        constexpr glm::vec3 kTimber{ 0.30f, 0.18f, 0.10f };
        constexpr glm::vec3 kStartRed{ 0.62f, 0.07f, 0.05f };
        constexpr glm::vec3 kFinishBlue{ 0.06f, 0.17f, 0.45f };

        void BuildSnow(Scene& scene, Track& track)
        {
            constexpr i32 kChunk = 60; // slices: 120 m
            const auto columns = static_cast<i32>(kAcross.size());
            for (i32 first = 0; first + 1 < track.Slices.Num(); first += kChunk)
            {
                const i32 last = std::min(first + kChunk, track.Slices.Num() - 1);
                const glm::vec3 origin = track.Slices[first].Position;
                const auto strip = [&](i32 from, i32 to)
                {
                    Draft draft;
                    const i32 wide = to - from + 1;
                    for (i32 i = first; i <= last; ++i)
                    {
                        for (i32 j = from; j <= to; ++j)
                        {
                            const f32 across = kAcross[static_cast<sizet>(j)];
                            draft.Vertices.Add(Vertex{ OnBed(track.Slices[i], across) - origin, glm::vec3(0.0f), { across * 0.25f, static_cast<f32>(i) * kStep * 0.25f } });
                        }
                    }
                    for (i32 i = 0; i < last - first; ++i)
                    {
                        for (i32 j = 0; j + 1 < wide; ++j)
                        {
                            const auto here = static_cast<u32>(i * wide + j), next = here + static_cast<u32>(wide);
                            // Columns go to the left, slices downhill: counter-clockwise from above.
                            for (const u32 index : { here, next, here + 1, next, next + 1, here + 1 })
                                draft.Indices.Add(index);
                        }
                    }
                    return draft;
                };
                AddMesh(scene, track, "Toboggan run bed", strip(kBedFrom, kBedTo), origin, kBedColor, 0.45f);
                AddMesh(scene, track, "Toboggan run walls", strip(0, kBedFrom), origin, kWallColor, 0.9f);
                AddMesh(scene, track, "Toboggan run walls", strip(kBedTo, columns - 1), origin, kWallColor, 0.9f);

                Draft path;
                for (i32 i = first; i <= last; ++i)
                {
                    const auto& slice = track.Slices[i];
                    const glm::vec3 left = LeftOf(slice.Forward) * 0.55f;
                    for (const f32 side : { -1.0f, 1.0f })
                        path.Vertices.Add(Vertex{ slice.Path + left * side + glm::vec3(0.0f, slice.Tilt * 0.55f * side + 0.05f, 0.0f) - origin, glm::vec3(0.0f), { side, static_cast<f32>(i) * kStep * 0.25f } });
                }
                for (u32 i = 0; i < static_cast<u32>(last - first); ++i)
                {
                    const u32 here = 2 * i;
                    for (const u32 index : { here, here + 2, here + 1, here + 2, here + 3, here + 1 })
                        path.Indices.Add(index);
                }
                AddMesh(scene, track, "Toboggan run path", std::move(path), origin, kPathColor, 0.95f);
            }
        }

        // Two posts and a board across the bed.
        void BuildGate(Scene& scene, Track& track, i32 slice, const std::string& name, const glm::vec3& color)
        {
            const auto& at = track.Slices[std::clamp(slice, 0, track.Slices.Num() - 1)];
            const f32 yaw = YawOf(at.Forward);
            constexpr f32 kPost = 2.6f;
            // The board hangs level over the higher side, and both posts reach it from their own ground.
            const f32 board = std::max({ at.Position.y, OnBed(at, -kPost).y, OnBed(at, kPost).y }) + 2.6f;
            constexpr f32 kBuried = 0.4f;
            for (const f32 side : { -kPost, kPost })
            {
                const glm::vec3 foot = OnBed(at, side);
                const f32 tall = board + 0.4f - foot.y + kBuried;
                AddBox(scene, track, name, foot + glm::vec3(0.0f, 0.5f * tall - kBuried, 0.0f), { 0.16f, tall, 0.16f }, yaw, kTimber);
            }
            AddBox(scene, track, name, { at.Position.x, board, at.Position.z }, { 2.0f * kPost + 0.3f, 0.6f, 0.10f }, yaw, color);
        }

        void BuildHut(Scene& scene, Track& track)
        {
            if (!Project::HasAssetManager())
                return;
            const auto source = AssetManager::GetAsset<MeshSource>(AssetHandle(kHutAsset));
            if (!source)
            {
                OLO_CORE_ERROR("[Kestrel] The sled hire's model '{}' did not load; it is not drawn", kHutModel);
                return;
            }
            Entity entity = Owner(scene, track.Owners, "Sled hire");
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(track.Hut);
            transform.SetRotationEuler({ 0.0f, track.HutYaw, 0.0f });
            entity.AddComponent<MeshComponent>(source);
            Construction::ShareLods(scene, entity, source);
        }
    } // namespace

    f32 Profile(const Track::Slice& slice, f32 across)
    {
        const f32 side = std::abs(across);
        // Low edges that keep a sled on the bed, down to the ground outside.
        const f32 berm = kBerm * Ease(std::clamp((side - 1.4f) / 0.9f, 0.0f, 1.0f)) * (1.0f - Ease(std::clamp((side - 2.6f) / 1.2f, 0.0f, 1.0f)));
        const f32 out = across * slice.Outside;
        // The wall rises over the outer two metres of the bed and falls away behind its crest.
        const f32 wall = slice.Wall * std::abs(slice.Outside) * std::pow(std::clamp((out - 0.3f) / 2.2f, 0.0f, 1.0f), 1.5f) *
                         (1.0f - Ease(std::clamp((out - 3.0f) / 1.3f, 0.0f, 1.0f)));
        const f32 wave = slice.Wave * (1.0f - Ease(std::clamp((side - 2.3f) / 1.2f, 0.0f, 1.0f)));
        const f32 bed = kBedRise * (1.0f - Ease(std::clamp((side - 3.0f) / 1.0f, 0.0f, 1.0f)));
        // The outermost row goes into the ground, so no gap shows on a rough slope.
        const f32 skirt = 0.5f * Ease(std::clamp((side - 3.6f) / 0.7f, 0.0f, 1.0f));
        return bed + std::max(berm, wall) + wave - skirt;
    }

    std::optional<Figure> AtHut(const World& world, const Guests::Guest& guest)
    {
        const auto found = world.Tracks.find(guest.Trip.Run);
        if (found == world.Tracks.end() || found->second.Slices.IsEmpty())
            return std::nullopt;
        const Track& track = found->second;
        const glm::vec3 counter(std::sin(track.HutYaw), 0.0f, std::cos(track.HutYaw));
        Figure figure;
        figure.Position = InGroup(track.Hut + counter * 3.4f, counter, 3.0f, 1.6f, guest.Id, 64);
        figure.Yaw = track.HutYaw + kPi;
        return figure;
    }

    std::optional<Figure> Person(const World& world, const Guests::Guest& guest, f64 begin, f64 now)
    {
        using Guests::Errand;
        const auto found = world.Tracks.find(guest.Trip.Run);
        if (found == world.Tracks.end() || found->second.Slices.Num() < 2 || now < static_cast<f64>(guest.Since))
            return std::nullopt;
        const Track& track = found->second;
        const f64 until = static_cast<f64>(guest.WakeAt);
        begin = std::clamp(begin, static_cast<f64>(guest.Since), static_cast<f64>(guest.Since) + 0.5 * (until - static_cast<f64>(guest.Since)));
        const f32 share = static_cast<f32>(std::clamp((now - begin) / std::max(until - begin, 1.0), 0.0, 1.0));
        // Two have one sled, and the one that leads has the cord.
        const bool holds = guest.Trip.With == 0 || guest.Trip.Leads != 0;
        const auto& head = track.Slices[0];
        const auto& foot = track.Slices.Last();
        const glm::vec3 atFoot = InGroup(foot.Position + Flat(foot.Forward) * 3.0f - LeftOf(foot.Forward) * 4.5f, foot.Forward, 4.0f, 5.0f, guest.Trip.With && !holds ? guest.Trip.With : guest.Id, 62);
        const auto standing = [&](const glm::vec3& at, f32 yaw)
        {
            Figure figure;
            figure.Position = at + (holds ? glm::vec3(0.0f) : glm::vec3(0.7f, 0.0f, 0.2f));
            figure.Yaw = yaw;
            if (holds && guest.Trip.Sled != 0)
                figure.With = Sled{ guest.Id, at + glm::vec3(-0.6f, 0.02f, 0.0f), yaw, 0.0f, 0.0f };
            return figure;
        };
        switch (guest.About)
        {
            case Errand::Hire:
                return AtHut(world, guest);
            case Errand::Meet:
                return standing(atFoot, YawOf(-foot.Forward));
            case Errand::Climb:
            case Errand::Down:
                return OnPath(track, share, guest.About == Errand::Climb, guest.Id, holds);
            case Errand::ToLift:
            case Errand::ToStart:
            {
                const auto lift = track.Lifts.find(guest.Trip.Lift);
                if (lift == track.Lifts.end())
                    return standing(guest.About == Errand::ToLift ? atFoot : head.Path, YawOf(head.Forward));
                return guest.About == Errand::ToLift ? Walking(atFoot, lift->second.first, share, guest.Id, holds)
                                                     : Walking(lift->second.second, head.Path, share, guest.Id, holds);
            }
            case Errand::Partner:
            case Errand::Start:
            {
                // In a loose row behind the start; whoever is next moves up to it.
                const u64 own = guest.Trip.With && !holds ? guest.Trip.With : guest.Id;
                const f32 left = guest.About == Errand::Start ? static_cast<f32>(std::max(until - now, 0.0)) : 60.0f;
                const f32 back = 1.2f + std::min(left / static_cast<f32>(FunRuns::Tuning::kGapSeconds), 8.0f) * 2.0f;
                const glm::vec3 behind = head.Position - Flat(head.Forward) * back - LeftOf(head.Forward) * (0.8f * (Unit(own, 66) - 0.5f));
                return standing(behind + glm::vec3(0.0f, kBedRise, 0.0f), YawOf(head.Forward));
            }
            case Errand::Ride:
            {
                const f32 whole = std::max(static_cast<f32>(until - begin), 1.0f);
                const f32 gone = share * whole;
                const f32 fall = static_cast<f32>(guest.Trip.Fall) / 1'000.0f * static_cast<f32>(track.Slices.Num() - 1);
                const bool falls = guest.Trip.Fall > 0 && whole > kGetUp + 2.0f;
                const f32 riding = falls ? whole - kGetUp : whole;
                f32 ridden = gone;
                bool down = false;
                if (falls)
                {
                    const f32 when = track.Passes[std::clamp(static_cast<i32>(std::lround(fall)), 0, track.Passes.Num() - 1)] * riding;
                    down = gone >= when && gone < when + kGetUp;
                    ridden = gone < when ? gone : std::max(gone - kGetUp, when);
                }
                const f32 slice = SliceAt(track, ridden / riding);
                const auto here = Between(track, slice);
                const auto ahead = Between(track, slice + 0.7f);
                // Up the wall in a curve, a little to its own side on a straight.
                const f32 aside = 0.35f * (Unit(guest.Trip.With && !holds ? guest.Trip.With : guest.Id, 67) - 0.5f);
                const auto across = [&](const Track::Slice& at)
                { return aside + at.Outside * 1.15f * std::min(std::abs(at.Outside), 1.0f) * std::min(at.Wall / 0.8f + 0.35f, 1.0f); };
                const f32 side = across(here.At);
                const glm::vec3 on = OnBed(here.At, side), next = OnBed(ahead.At, across(ahead.At));
                const glm::vec3 way = next - on;
                const f32 flat = std::max(glm::length(glm::vec2(way.x, way.z)), 1e-3f);
                Figure figure;
                figure.Yaw = YawOf(way);
                const f32 lean = std::atan(here.At.Tilt + (Profile(here.At, side + 0.3f) - Profile(here.At, side - 0.3f)) / 0.6f);
                figure.Up = glm::normalize(glm::vec3(0.0f, 1.0f, 0.0f) - Flat(way) * (way.y / flat) - LeftOf(way) * std::tan(lean));
                if (down)
                {
                    const glm::vec3 beside = OnBed(here.At, side) + LeftOf(here.At.Forward) * (here.At.Outside < 0.0f ? -1.0f : 1.0f) * (holds ? 0.9f : 1.6f);
                    figure.Position = beside + glm::vec3(0.0f, 0.1f, 0.0f);
                    figure.Pose = Look::Tumble;
                    if (holds)
                        figure.With = Sled{ guest.Id, on + glm::vec3(0.0f, 0.25f, 0.0f), figure.Yaw + 0.7f, 0.0f, 1.7f };
                    return figure;
                }
                const glm::vec3 seat = way / flat * (guest.Trip.With == 0 ? -0.05f : holds ? -0.40f
                                                                                           : 0.18f);
                figure.Position = on + seat + glm::vec3(0.0f, kSeat, 0.0f);
                figure.Pose = Look::Sit;
                if (holds)
                    figure.With = Sled{ guest.Id, on, figure.Yaw, std::atan2(way.y, flat), lean };
                return figure;
            }
            default:
                break;
        }
        return std::nullopt;
    }

    void Refresh(const Scene& scene, World& world)
    {
        const auto* site = Construction::Find(scene);
        const auto* guests = Guests::Find(scene);
        const auto* field = Snow::Find(scene);
        if (!site)
        {
            world.Tracks.clear();
            return;
        }
        // What can change a run's look, in steps too small to see: its wear by twentieths, the snow by the hour.
        CanonicalHasher seen;
        seen.WriteU64(site->Revision);
        seen.WriteU64(PisteNetwork::RevisionOf(scene));
        seen.WriteU64(field ? field->Hours : 0);
        // The first picture can come before the climate and the content are there.
        const auto* climate = Weather::Find(scene);
        seen.WriteU32(climate && climate->Microclimate ? 1u : 0u);
        const auto content = Content::ForScene(scene);
        seen.WriteU64(content ? content->GetFingerprint().Value : 0);
        if (guests)
        {
            for (const auto& state : guests->FunRuns)
            {
                seen.WriteU64(state.Run);
                for (const u16 wear : state.Wear)
                    seen.WriteU32(wear / 50u);
            }
        }
        const u64 now = seen.Finish();
        if (now == world.Seen)
            return;
        std::unordered_map<u64, Track> tracks;
        const auto read = Construction::WithGroundHeights(scene, *site, Construction::TerrainRead::Preview,
                                                          [&](const Construction::GroundHeightQuery& height, const Construction::GroundCellCrossings&, const LiftLine::BandCeiling&)
                                                          {
            for (const auto& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Run || record.Run.Line.Num() < 2)
                    continue;
                const auto& line = record.Run.Line;
                const auto snow = FunRuns::SnowOn(scene, { line.GetData(), static_cast<sizet>(line.Num()) });
                const auto* state = guests ? FunRuns::StateOf(*guests, record.Id) : nullptr;
                const FunRuns::Course course = FunRuns::CourseOf(record.Run, snow, state);
                CanonicalHasher key;
                key.WriteU64(record.BuiltAt);
                key.WriteU64(record.Id);
                for (const auto* heights : { &course.Wall, &course.Wave })
                {
                    for (const i32 centimetres : *heights)
                        key.WriteU32(static_cast<u32>(centimetres / 5));
                }
                Track track;
                track.Key = key.Finish();
                const auto old = world.Tracks.find(record.Id);
                const bool same = old != world.Tracks.end() && old->second.Key == track.Key;
                if (old != world.Tracks.end())
                {
                    track.Owners = old->second.Owners;
                    track.Built = same && old->second.Built;
                }
                const auto ground = [&](const glm::vec3& at, f32 known)
                { return height({ at.x, at.z }).value_or(known); };
                for (i32 i = 0; i < line.Num(); ++i)
                {
                    const auto& a = line[std::max(i - 1, 0)];
                    const auto& b = line[std::min(i + 1, line.Num() - 1)];
                    Track::Slice slice;
                    slice.Position = { static_cast<f32>(line[i].X / 100.0), static_cast<f32>(line[i].Height / 100.0), static_cast<f32>(line[i].Z / 100.0) };
                    slice.Forward = glm::normalize(glm::vec3(static_cast<f32>(b.X - a.X), static_cast<f32>(b.Height - a.Height), static_cast<f32>(b.Z - a.Z)) + glm::vec3(0.0f, 0.0f, 1e-4f));
                    const glm::vec3 left = LeftOf(slice.Forward);
                    const f32 high = ground(slice.Position + left * 2.5f, slice.Position.y), low = ground(slice.Position - left * 2.5f, slice.Position.y);
                    slice.Tilt = (high - low) / 5.0f;
                    slice.Path = slice.Position - left * FunRuns::Tuning::kPathOffset;
                    slice.Path.y = ground(slice.Path, slice.Position.y);
                    // Which way the curve goes: its wall is on the other side.
                    if (course.Radius[i] > 0)
                    {
                        const auto& p = line[std::max(i - 2, 0)];
                        const auto& q = line[std::min(i + 2, line.Num() - 1)];
                        const f64 turn = (static_cast<f64>(line[i].Z) - p.Z) * (static_cast<f64>(q.X) - line[i].X) - (static_cast<f64>(line[i].X) - p.X) * (static_cast<f64>(q.Z) - line[i].Z);
                        slice.Outside = turn > 0.0 ? -1.0f : 1.0f;
                    }
                    slice.Wall = static_cast<f32>(course.Wall[i]) / 100.0f;
                    track.Slices.Add(slice);
                }
                // Into and out of a curve the wall grows over a few metres.
                for (i32 pass = 0; pass < 3; ++pass)
                {
                    TArray<f32> outside, wall;
                    for (i32 i = 0; i < track.Slices.Num(); ++i)
                    {
                        const auto& p = track.Slices[std::max(i - 1, 0)];
                        const auto& n = track.Slices[std::min(i + 1, track.Slices.Num() - 1)];
                        outside.Add(0.25f * p.Outside + 0.5f * track.Slices[i].Outside + 0.25f * n.Outside);
                        wall.Add(std::max({ track.Slices[i].Wall, 0.7f * p.Wall, 0.7f * n.Wall }));
                    }
                    for (i32 i = 0; i < track.Slices.Num(); ++i)
                    {
                        track.Slices[i].Outside = outside[i];
                        track.Slices[i].Wall = wall[i];
                    }
                }
                for (const auto& piece : course.Pieces)
                {
                    if (piece.Kind != FunRuns::PieceKind::Waves)
                        continue;
                    for (i32 i = piece.First; i <= piece.Last && i < track.Slices.Num(); ++i)
                    {
                        const f32 along = static_cast<f32>(i - piece.First) * kStep / (FunRuns::Tuning::kWaveLengthCm / 100.0f);
                        track.Slices[i].Wave = static_cast<f32>(course.Wave[i]) / 100.0f * 0.5f * (1.0f - std::cos(2.0f * kPi * along));
                    }
                }
                TArray<i32> speeds;
                (void)FunRuns::RideDown(course, FunRuns::Surface{}, FunRuns::Rider{ 500, -300 }, &speeds);
                f32 time = 0.0f;
                for (i32 i = 0; i < track.Slices.Num(); ++i)
                {
                    track.Passes.Add(time);
                    time += kStep / std::max(static_cast<f32>(i < speeds.Num() ? speeds[i] : 100) / 100.0f, 0.5f);
                }
                const f32 whole = std::max(track.Passes.Last(), 1e-3f);
                for (f32& pass : track.Passes)
                    pass /= whole;

                const auto& foot = track.Slices.Last();
                track.Hut = foot.Position - LeftOf(foot.Forward) * FunRuns::Tuning::kHutAside;
                track.Hut.y = ground(track.Hut, foot.Position.y);
                track.HutYaw = YawOf(LeftOf(foot.Forward)); // its counter looks at the finish
                TArray<FunRuns::LiftWay> ways;
                FunRuns::LiftWaysOf(scene, record, ways);
                const auto* network = PisteNetwork::Find(scene);
                for (const auto& way : ways)
                {
                    const auto place = [&](u64 node)
                    {
                        const auto at = network->GetNodes().at(node).Position;
                        glm::vec3 point(static_cast<f32>(at.X / 100.0), 0.0f, static_cast<f32>(at.Z / 100.0));
                        point.y = ground(point, foot.Position.y);
                        return point;
                    };
                    track.Lifts.emplace(way.Lift, std::pair{ place(way.Bottom), place(way.Top) });
                }
                tracks.emplace(record.Id, std::move(track));
            } });
        if (!read.Accepted)
            return;
        // What is gone keeps its entities until Build takes them away.
        for (auto& [id, old] : world.Tracks)
        {
            if (!tracks.contains(id) && !old.Owners.IsEmpty())
            {
                Track gone;
                gone.Owners = std::move(old.Owners);
                tracks.emplace(id, std::move(gone));
            }
        }
        world.Tracks = std::move(tracks);
        world.Seen = now;
    }

    void Build(Scene& scene, World& world)
    {
        for (auto it = world.Tracks.begin(); it != world.Tracks.end();)
        {
            Track& track = it->second;
            if (track.Slices.IsEmpty())
            {
                Clear(scene, track.Owners);
                it = world.Tracks.erase(it);
                continue;
            }
            if (!track.Built)
            {
                Clear(scene, track.Owners);
                BuildSnow(scene, track);
                BuildGate(scene, track, 1, "Toboggan run start", kStartRed);
                BuildGate(scene, track, track.Slices.Num() - 6, "Toboggan run finish", kFinishBlue);
                BuildHut(scene, track);
                track.Built = true;
            }
            ++it;
        }
        if (world.Sleds != 0 && scene.TryGetEntityWithUUID(UUID(world.Sleds)))
            return;
        world.Sleds = 0;
        if (world.Tracks.empty() || !Project::HasAssetManager())
            return;
        const auto model = AssetManager::GetAsset<MeshSource>(AssetHandle(kSledAsset));
        if (!model)
        {
            OLO_CORE_ERROR("[Kestrel] The sled '{}' did not load; sleds are not drawn", kSledModel);
            return;
        }
        Entity entity = scene.CreateEntity("Toboggans");
        scene.MarkRuntimeOwned(entity);
        world.Sleds = static_cast<u64>(entity.GetUUID());
        auto& batch = entity.AddComponent<InstancedMeshComponent>();
        batch.UseGPUSceneHistory = true;
        batch.CastShadows = true;
        batch.MeshSource = model;
        batch.OverrideMaterial = model->GetImportedMaterialForSubmesh(0);
    }

    void Draw(Scene& scene, World& world, std::span<const Sled> sleds)
    {
        auto owner = world.Sleds ? scene.TryGetEntityWithUUID(UUID(world.Sleds)) : std::nullopt;
        if (!owner || !owner->HasComponent<InstancedMeshComponent>())
            return;
        auto& instances = owner->GetComponent<InstancedMeshComponent>().Instances;
        std::unordered_map<u64, glm::mat4> before;
        for (const InstanceData& instance : instances)
            before.emplace(instance.StableID, instance.Transform);
        instances.Reset();
        const glm::vec3 origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        for (const Sled& sled : sleds)
        {
            glm::mat4 transform = glm::translate(glm::mat4(1.0f), sled.Position - origin);
            transform = glm::rotate(transform, sled.Yaw, glm::vec3(0, 1, 0));
            transform = glm::rotate(transform, -sled.Pitch, glm::vec3(1, 0, 0));
            transform = glm::rotate(transform, sled.Roll, glm::vec3(0, 0, 1));
            InstanceData instance;
            instance.Transform = transform;
            instance.Normal = glm::transpose(glm::inverse(transform));
            const auto known = before.find(sled.Guest);
            instance.PrevTransform = known != before.end() ? known->second : transform;
            instance.StableID = sled.Guest;
            instances.Add(instance);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.AddPackagedContent(std::string(kSledModel));
        registry.AddPackagedContent(std::string(kHutModel));
    }
} // namespace Kestrel::FunRunVisuals
