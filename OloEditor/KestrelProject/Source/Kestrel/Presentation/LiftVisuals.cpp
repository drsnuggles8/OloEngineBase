#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LiftVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/ShownView.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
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
#include "OloEngine/Wind/WindField.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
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
        // Radians a hanging part leans per m/s of crosswind. A chair is heavy
        // for its size; the bare cable gives way to the same gust further.
        constexpr f32 kChairLean = 0.004f;
        constexpr f32 kCableLean = 0.012f;
        // The rope tow's return passes this far above the rope going up, on every post.
        constexpr f64 kReturnRise = 1.25;
        constexpr f32 kSeatDrop = 2.40f;
        // How high above the snow a rider has the rope tow's handle, and the T-bar: between bar and hand.
        constexpr f32 kHandleMetres = 0.80f;
        constexpr f32 kBarMetres = 0.95f;
        // The ends of the T-bar's bar hang this much below its middle, where a hand has them.
        constexpr f32 kBarEndDroop = 0.016f;
        // The symbol over a station, in pixels of a 1080-line view at 100 % text.
        constexpr f32 kSymbolPx = 28.0f;
        constexpr glm::vec4 kSymbolPlate{ 0.07f, 0.09f, 0.13f, 0.90f };
        constexpr glm::vec4 kSymbolWait{ 1.0f, 0.76f, 0.28f, 1.0f };
        constexpr glm::vec4 kSymbolStop{ 1.0f, 0.55f, 0.50f, 1.0f };
        constexpr f32 kSymbolGapPx = 4.0f;
        // It hangs this far above the station's roof, or above people's heads.
        constexpr f32 kSymbolAboveStation = 2.0f;

        // Registry handles and the #1930 attachment table in Assets/Models/Lifts.
        struct Parts
        {
            std::string_view Tower;
            u64 TowerAsset;
            std::string_view Carrier;
            u64 CarrierAsset;
            f32 Height;
            f32 Gauge;
            // The two stations (#2147): the height their wheel carries both ropes at, how
            // far from its axle the guide wheels stand up to which the ropes run level
            // (valley, top), and how far above the wheel the roof or people's heads reach.
            std::array<std::string_view, 2> Station;
            std::array<u64, 2> StationAsset;
            f32 StationRope;
            std::array<f32, 2> StationLevel;
            f32 StationCrown;
        };

        constexpr std::array<Parts, 4> kParts{ {
            { "Models/Lifts/RopeTow/RopeTowPost.gltf", 3329121325424926832ull, "Models/Lifts/RopeTow/RopeTowHandle.gltf", 10827953310217479012ull, 1.12f, 1.8f, { "Models/Lifts/RopeTow/RopeTowDrive.gltf", "Models/Lifts/RopeTow/RopeTowReturn.gltf" }, { 8445046446818867936ull, 9183208958141294921ull }, 1.0f, { 1.35f, 1.35f }, 1.25f },
            { "Models/Lifts/TBar/TBarTower.gltf", 7873262816215073066ull, "Models/Lifts/TBar/TBarCarrier.gltf", 13465312571516695807ull, 7.41f, 3.0f, { "Models/Lifts/TBar/TBarValleyStation.gltf", "Models/Lifts/TBar/TBarTopStation.gltf" }, { 16917885661237776948ull, 14261979164709242931ull }, 5.0f, { 2.05f, 2.05f }, 1.3f },
            { "Models/Lifts/SingleChair/SingleChairTower.gltf", 2289705150573591279ull, "Models/Lifts/SingleChair/SingleChairCarrier.gltf", 4762551842555874171ull, 8.91f, 2.4f, { "Models/Lifts/SingleChair/SingleChairValleyStation.gltf", "Models/Lifts/SingleChair/SingleChairTopStation.gltf" }, { 12992788231816620589ull, 3032288956794060256ull }, 3.2f, { 1.42f, 1.77f }, 0.0f },
            { "Models/Lifts/DoubleChair/DoubleChairTower.gltf", 11941075941283540225ull, "Models/Lifts/DoubleChair/DoubleChairCarrier.gltf", 16709541330268048486ull, 10.91f, 4.2f, { "Models/Lifts/DoubleChair/DoubleChairValleyStation.gltf", "Models/Lifts/DoubleChair/DoubleChairTopStation.gltf" }, { 1226755941000828329ull, 10570583523669378270ull }, 3.6f, { 2.70f, 2.70f }, 2.8f },
        } };
        // A station stands where its wheel is on the rope: a lift type carries its rope at
        // the height of its model's wheel (LiftTypes.olocontent).
        constexpr f32 kStationRopeAgrees = 0.05f;
        // What turns with the wheel: this far beyond the rope and to either side of its plane.
        constexpr f32 kWheelRim = 0.05f;
        constexpr f32 kWheelHalfDepth = 0.21f;
        // How far the tow's handle hangs below the rope (its model reaches 0.448 m).
        constexpr f64 kTowHandleDrop = 0.45;
        // A T-bar let go of is wound in again within this distance.
        constexpr f32 kBarUpMetres = 1.5f;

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

        // The supports the drawn rope hangs from. Between a station's wheel and its
        // guide wheels it runs level, or it would jump out of the wheel's groove, so the
        // first and last spans hang from the guide wheels. The engineering checked a rope
        // that climbs from the wheel itself, which is higher where the ground climbs: at a
        // station too steep for the level piece the rope is the one that was checked, and
        // it passes over the guide wheels.
        LiftLine::Layout HungFromGuideWheels(const Scene& scene, const Line& line, const LiftLine::Geometry& geometry)
        {
            const auto& layout = line.Layout;
            const auto& level = PartsFor(line.Machine).StationLevel;
            LiftLine::Layout hung = layout;
            hung.Supports[0].Distance += level[0];
            hung.Supports.Last().Distance -= level[1];
            // A T-bar's bar is wound in where the rope runs low.
            const f64 hangs = line.Machine.Aerial ? geometry.CarrierDrop + LiftLine::kCarrierGap : line.Tow ? kTowHandleDrop
                                                                                                            : 0.0;
            const auto* site = Construction::Find(scene);
            if (hangs <= 0.0 || !site)
                return hung;
            struct Reading
            {
                f64 At;
                f64 Ground;
            };
            // Under both ropes, on the two spans the level pieces lower, and right at the
            // guide wheels, where that is most. The engineering reads the ground under the
            // middle of the line; across a slope one rope runs lower than that. Its own ground,
            // not the drawn one: this keeps the clearance that was checked.
            TArray<Reading> readings;
            (void)Construction::WithGroundHeights(scene, *site, Construction::TerrainRead::Preview,
                                                  [&](const auto& ground, const auto& cells, const auto&)
                                                  {
                const auto direction = layout.Direction();
                const auto across = glm::dvec2(direction.y, -direction.x) * (0.5 * line.Gauge);
                const f64 first = layout.Supports[1].Distance;
                const f64 last = layout.Supports[layout.Supports.Num() - 2].Distance;
                for (const f64 side : { 1.0, -1.0 })
                {
                    // Where the ground bends, too: a crest lies on a cell line of the height field.
                    TArray<f64> places;
                    cells(layout.Bottom + side * across, layout.Top + side * across, places);
                    places.Add(level[0]);
                    places.Add(layout.Horizontal - level[1]);
                    constexpr f64 step = 0.25;
                    for (i32 i = 1; i * step < layout.Horizontal; ++i)
                        places.Add(i * step);
                    for (const f64 at : places)
                    {
                        if (at <= 0.0 || at >= layout.Horizontal || (at > first && at < last))
                            continue;
                        if (const auto height = ground(glm::vec2(layout.PointAt(at) + side * across)))
                            readings.Add({ at, *height });
                    }
                } });
            const auto clearance = [&](const Reading& reading)
            { return LiftLine::RopeHeightAt(hung, geometry, reading.At, true) - reading.Ground; };
            // Too low, and lower than the rope that was checked: that one is no help elsewhere.
            const auto lowered = [&](const Reading& reading)
            {
                return clearance(reading) < hangs - 1.0e-3 &&
                       LiftLine::RopeHeightAt(hung, geometry, reading.At, true) < LiftLine::RopeHeightAt(layout, geometry, reading.At, true) - 1.0e-6;
            };
            for (i32 round = 0; round < 2; ++round)
            {
                const auto low = std::ranges::find_if(readings, lowered);
                if (low == readings.end())
                    break;
                // The nearer station's level piece is what lowers it, unless that is gone already.
                const bool valleyIsLevel = hung.Supports[0].Distance > layout.Supports[0].Distance;
                const bool topIsLevel = hung.Supports.Last().Distance < layout.Supports.Last().Distance;
                const bool valley = valleyIsLevel && (!topIsLevel || low->At < 0.5 * layout.Horizontal);
                OLO_WARN("[Kestrel] The ground at a lift's {} station is too steep for its rope to run level to the guide wheels: it would pass {:.2f} m above "
                         "it, {:.1f} m along the line, and needs {:.2f} m. It leaves the wheel as the line was engineered",
                         valley ? "valley" : "top", clearance(*low), low->At, hangs);
                if (valley)
                    hung.Supports[0].Distance = layout.Supports[0].Distance;
                else
                    hung.Supports.Last().Distance = layout.Supports.Last().Distance;
            }
            return hung;
        }

        bool BuildPath(const Scene& scene, Line& line, const LiftLine::Geometry& geometry)
        {
            // Include the exact stored contact on each train. In between, use
            // the same loaded catenary the crossing and clearance checks used.
            const auto& layout = line.Layout;
            line.Hung = HungFromGuideWheels(scene, line, geometry);
            const auto& hung = line.Hung;
            TArray<glm::dvec3> centres;
            TArray<f64> rise; // of the tow's return: none at the wheels, all of it on the posts
            const i32 last = layout.Supports.Num() - 1;
            const auto add = [&](f64 distance, f64 raised)
            {
                const auto p = layout.PointAt(distance);
                centres.Add({ p.x, LiftLine::RopeHeightAt(hung, geometry, distance, true), p.y });
                rise.Add(line.Tow ? raised : 0.0);
            };
            if (hung.Supports[0].Distance > layout.Supports[0].Distance)
                add(layout.Supports[0].Distance, 0.0);
            for (i32 i = 1; i <= last; ++i)
            {
                const auto& a = hung.Supports[i - 1];
                const auto& b = hung.Supports[i];
                const f64 from = i == 1 ? 0.0 : kReturnRise;
                const f64 to = i == last ? 0.0 : kReturnRise;
                const f64 span = b.Distance - a.Distance;
                if (!std::isfinite(span) || span <= 0.0 || b.Distance > LiftLine::kMaxLineMetres)
                    return false;
                const i32 n = std::max(2, static_cast<i32>(std::ceil(span / 4.0)));
                for (i32 j = i == 1 ? 0 : 1; j <= n; ++j)
                {
                    const f64 d = j == n ? b.Distance : a.Distance + span * j / n;
                    add(d, glm::mix(from, to, static_cast<f64>(j) / n));
                }
            }
            if (hung.Supports[last].Distance < layout.Supports[last].Distance)
                add(layout.Supports[last].Distance, 0.0);
            line.Rope = RopePath::Build({ centres.GetData(), static_cast<sizet>(centres.Num()) }, line.Gauge,
                                        { rise.GetData(), static_cast<sizet>(rise.Num()) });
            if (line.Rope.Length() <= 0.0)
                return false;
            if (!line.Machine.Aerial)
            {
                // Skis follow the snow under the uphill strand. The recoil
                // cable can extend without dragging the guest into the air.
                // A bar coming back must clear the snow on its own side.
                const auto* site = Construction::Find(scene);
                // Close enough to follow the edge of the level ground at the stations (#2157).
                constexpr f64 step = 0.5;
                const i32 n = static_cast<i32>(std::ceil(layout.Horizontal / step));
                for (i32 j = 0; j <= n; ++j)
                {
                    const f64 fraction = static_cast<f64>(j) / n;
                    const auto point = layout.PointAt(layout.Horizontal * fraction);
                    const auto dir = layout.Direction();
                    const auto across = glm::dvec2(dir.y, -dir.x) * (0.5 * line.Gauge);
                    const auto read = [&](glm::dvec2 at)
                    {
                        const auto ground = Construction::ReadDrawnHeight(scene, *site, glm::vec2(at));
                        return ground.value_or(static_cast<f32>(layout.Supports[0].Ground + fraction * layout.Rise));
                    };
                    line.Ground.Add(read(point + across));
                    line.ReturnGround.Add(read(point - across));
                }
            }
            return true;
        }

        f32 GroundAt(const Line& line, glm::vec3 position)
        {
            const auto offset = glm::dvec2(position.x, position.z) - line.Layout.Bottom;
            const auto dir = line.Layout.Direction();
            const f64 along = glm::dot(offset, dir);
            const f64 index = std::clamp(along / line.Layout.Horizontal, 0.0, 1.0) * (line.Ground.Num() - 1);
            const auto i = std::min(static_cast<i32>(index), line.Ground.Num() - 2);
            // Between the two ropes, on the way round a wheel, blend from one side to the other.
            const f64 across = glm::dot(offset, glm::dvec2(dir.y, -dir.x));
            const auto back = static_cast<f32>(std::clamp(0.5 - across / line.Gauge, 0.0, 1.0));
            const auto part = static_cast<f32>(index - i);
            return glm::mix(glm::mix(line.Ground[i], line.Ground[i + 1], part),
                            glm::mix(line.ReturnGround[i], line.ReturnGround[i + 1], part), back);
        }

        // The side the uphill rope runs on.
        glm::dvec3 Across(const Line& line)
        {
            const auto dir = line.Layout.Direction();
            return { dir.y, 0.0, -dir.x };
        }

        // A haul rope of 28 mm, a tow's of 22.
        f32 CableThickness(const Line& line)
        {
            return line.Tow ? 0.022f : 0.028f;
        }

        // The support that ends the span a point of the cable hangs in, or 0
        // at a station, where the wheel and its guide wheels hold the cable.
        i32 SpanAt(const Line& line, const glm::dvec3& position)
        {
            const auto& supports = line.Hung.Supports;
            const f64 along = glm::dot(glm::dvec2(position.x, position.z) - line.Layout.Bottom, line.Layout.Direction());
            if (along <= supports[0].Distance || along >= supports.Last().Distance)
                return 0;
            i32 span = 1;
            while (span + 1 < supports.Num() && along > supports[span].Distance)
                ++span;
            return span;
        }

        // The swayed span: every point moves aside by its depth below the
        // straight line between its two supports, so the whole sag leans as one
        // and the cable stays on the sheaves. For positions relative to anchor.
        glm::dmat4 SwayedSpan(const Line& line, i32 span, const glm::dvec3& anchor)
        {
            glm::dmat4 shear(1.0);
            if (span == 0 || span >= line.Sway.Num())
                return shear;
            const auto& a = line.Hung.Supports[span - 1];
            const auto& b = line.Hung.Supports[span];
            const auto dir = line.Layout.Direction();
            const auto foot = line.Layout.PointAt(a.Distance);
            const f64 top = a.Ground + a.Height;
            const f64 slope = (b.Ground + b.Height - top) / (b.Distance - a.Distance);
            const glm::dvec3 depth(slope * dir.x, -1.0, slope * dir.y);
            const glm::dvec3 aside = Across(line) * static_cast<f64>(line.Sway[span]);
            for (i32 axis = 0; axis < 3; ++axis)
                shear[axis] += glm::dvec4(aside * depth[axis], 0.0);
            shear[3] -= glm::dvec4(aside * glm::dot(depth, glm::dvec3(foot.x, top, foot.y) - anchor), 0.0);
            return shear;
        }

        glm::mat4 SupportFrame(const Line& line, const LiftLine::Support& support)
        {
            return LiftVisuals::SupportFrame(line.Layout, support);
        }

        f32 WheelRadius(const Line& line)
        {
            return 0.5f * line.Gauge;
        }

        // The bullwheel in its station's frame, level on an upright axle:
        // origin at hub, +X toward outgoing strand, +Z uphill.
        glm::mat4 WheelInStation(f32 height)
        {
            return glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, height, 0.0f));
        }

        const LiftLine::Support& SupportAt(const Line& line, i32 end)
        {
            return end == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
        }

        // Of station `end` (0 = bottom, 1 = top), in the world.
        glm::mat4 WheelFrame(const Line& line, i32 end)
        {
            const auto& support = SupportAt(line, end);
            return SupportFrame(line, support) * WheelInStation(static_cast<f32>(support.Height));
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

        // What one instanced batch draws: a mesh and the one material the
        // rigid path gives all of it (none: the instance colours alone).
        struct Look
        {
            Ref<MeshSource> Mesh;
            Ref<Material> Paint;
        };

        InstancedMeshComponent& Batch(Scene& scene, TArray<u64>& owners, const std::string& name, const Look& look)
        {
            auto owner = Owner(scene, owners, name);
            auto& batch = owner.AddComponent<InstancedMeshComponent>();
            batch.UseGPUSceneHistory = true;
            batch.CastShadows = false;
            batch.MeshSource = look.Mesh;
            batch.OverrideMaterial = look.Paint;
            return batch;
        }

        Ref<MeshSource> Part(u64 handle, bool loadModels)
        {
            if (!loadModels || !Project::HasAssetManager())
                return {};
            auto result = AssetManager::GetAsset<MeshSource>(AssetHandle(handle));
            if (!result)
                OLO_ERROR("[Kestrel] Lift part {} could not be loaded", handle);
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

        // A part built from one trim sheet (#2147) keeps its material. A part
        // with several cannot: one of them would dress the whole mesh.
        Look RigidPart(u64 asset, bool loadModels, f32 nominal = 0, f32 height = 0)
        {
            const auto model = Part(asset, loadModels);
            if (!model)
                return {};
            Look look;
            look.Mesh = BuildFittedTowerMesh(*model, nominal, height);
            if (model->GetSubmeshes().Num() == 1)
                look.Paint = model->GetImportedMaterialForSubmesh(0);
            return look;
        }

        // The triangles of a part between two heights, as their own mesh with the part's material.
        Look RigidPiece(u64 asset, bool loadModels, f32 low, f32 high)
        {
            const auto model = Part(asset, loadModels);
            if (!model)
                return {};
            const auto& all = model->GetVertices();
            const auto& order = model->GetIndices();
            TArray<Vertex> vertices;
            TArray<u32> indices;
            std::unordered_map<u32, u32> kept;
            for (i32 i = 0; i + 2 < order.Num(); i += 3)
            {
                const f32 y = (all[order[i]].Position.y + all[order[i + 1]].Position.y + all[order[i + 2]].Position.y) / 3.0f;
                if (y < low || y >= high)
                    continue;
                for (i32 corner = 0; corner < 3; ++corner)
                {
                    const auto [slot, fresh] = kept.try_emplace(order[i + corner], static_cast<u32>(vertices.Num()));
                    if (fresh)
                        vertices.Add(all[order[i + corner]]);
                    indices.Add(slot->second);
                }
            }
            if (indices.IsEmpty())
            {
                OLO_ERROR("[Kestrel] Lift part {} has nothing between {} and {} m", asset, low, high);
                return {};
            }
            Look look;
            look.Mesh = RigidMesh(std::move(vertices), std::move(indices));
            if (model->GetSubmeshes().Num() == 1)
                look.Paint = model->GetImportedMaterialForSubmesh(0);
            return look;
        }

        // A station has many materials and the rigid path draws one a batch, so each
        // material is its own piece. The wheel's are apart, in the wheel's frame.
        struct PieceList
        {
            TArray<Ref<MeshSource>> Meshes;
            TArray<Ref<Material>> Paints;

            void Add(const Look& look)
            {
                Meshes.Add(look.Mesh);
                Paints.Add(look.Paint);
            }
        };

        struct StationPieces
        {
            PieceList Fixed;
            PieceList Wheel;
        };

        StationPieces CutStation(u64 asset, bool loadModels, const glm::mat4& wheel, f32 radius)
        {
            StationPieces pieces;
            const auto model = Part(asset, loadModels);
            if (!model)
            {
                // Headless: the placements, without meshes.
                pieces.Fixed.Add({});
                pieces.Wheel.Add({});
                return pieces;
            }
            const auto& all = model->GetVertices();
            const auto& order = model->GetIndices();
            const glm::mat4 toWheel = glm::inverse(wheel);
            for (i32 part = 0; part < model->GetSubmeshes().Num(); ++part)
            {
                const auto& submesh = model->GetSubmeshes()[part];
                std::array<TArray<Vertex>, 2> vertices;
                std::array<TArray<u32>, 2> indices;
                std::array<std::unordered_map<u32, u32>, 2> kept;
                const u32 last = std::min(submesh.m_BaseIndex + submesh.m_IndexCount, static_cast<u32>(order.Num()));
                for (u32 i = submesh.m_BaseIndex; i + 2 < last; i += 3)
                {
                    glm::vec3 middle(0.0f);
                    for (u32 corner = 0; corner < 3; ++corner)
                        middle += all[static_cast<i32>(order[static_cast<i32>(i + corner)])].Position / 3.0f;
                    const auto at = glm::vec3(toWheel * glm::vec4(middle, 1.0f));
                    const sizet turns = std::abs(at.y) <= kWheelHalfDepth && std::hypot(at.x, at.z) <= radius + kWheelRim ? 1 : 0;
                    for (u32 corner = 0; corner < 3; ++corner)
                    {
                        const u32 index = order[static_cast<i32>(i + corner)];
                        const auto [slot, fresh] = kept[turns].try_emplace(index, static_cast<u32>(vertices[turns].Num()));
                        if (fresh)
                        {
                            Vertex vertex = all[static_cast<i32>(index)];
                            if (turns)
                            {
                                vertex.Position = glm::vec3(toWheel * glm::vec4(vertex.Position, 1.0f));
                                vertex.Normal = glm::mat3(toWheel) * vertex.Normal;
                            }
                            vertices[turns].Add(vertex);
                        }
                        indices[turns].Add(slot->second);
                    }
                }
                for (const sizet turns : { sizet{ 0 }, sizet{ 1 } })
                {
                    if (indices[turns].IsEmpty())
                        continue;
                    Look look;
                    look.Mesh = RigidMesh(std::move(vertices[turns]), std::move(indices[turns]));
                    look.Paint = model->GetImportedMaterialForSubmesh(static_cast<u32>(part));
                    (turns ? pieces.Wheel : pieces.Fixed).Add(look);
                }
            }
            if (pieces.Wheel.Meshes.IsEmpty())
                OLO_ERROR("[Kestrel] Lift station {} has no wheel where the rope runs; it is drawn without one that turns", asset);
            return pieces;
        }

        // A symbol keeps its share of the view's height at every resolution and grows with the
        // player's text.
        f32 SymbolSide(const Scene& scene)
        {
            const f32 view = std::max(1.0f, static_cast<f32>(scene.GetViewportHeight()) / 1080.0f);
            const f32 text = std::clamp(Accessibility::ResolveFontSize(kSymbolPx) / kSymbolPx, 1.0f, 3.0f);
            return std::round(kSymbolPx * view * text);
        }

        // Shape and colour both say which: a barred disc, gusts, people, a warning triangle.
        struct SymbolLook
        {
            std::string_view Icon;
            glm::vec4 Color{ 0.0f };
        };
        SymbolLook LookOf(Attention attention)
        {
            switch (attention)
            {
                case Attention::Closed:
                    return { "no", kSymbolStop };
                case Attention::Wind:
                    return { "wind", kSymbolWait };
                case Attention::Queue:
                    return { "guests", kSymbolWait };
                case Attention::Fault:
                    return { "problems", kSymbolStop };
                case Attention::None:
                    break;
            }
            return {};
        }

        bool IsFiniteMat4(const glm::mat4& m)
        {
            for (i32 c = 0; c < 4; ++c)
                for (i32 r = 0; r < 4; ++r)
                    if (!std::isfinite(m[c][r]))
                        return false;
            return true;
        }

        bool IsIdentityMat4(const glm::mat4& m)
        {
            constexpr glm::mat4 kIdentity(1.0f);
            for (i32 c = 0; c < 4; ++c)
                for (i32 r = 0; r < 4; ++r)
                    if (std::abs(m[c][r] - kIdentity[c][r]) > 1e-6f)
                        return false;
            return true;
        }

        bool TryPrimaryCameraVP(const Scene& scene, glm::mat4& outVP)
        {
            const Entity primary = scene.GetPrimaryCameraEntity();
            if (!primary || !primary.HasComponent<CameraComponent>())
                return false;
            const auto& cam = primary.GetComponent<CameraComponent>();
            const glm::mat4 worldTransform = scene.GetWorldTransform(static_cast<entt::entity>(primary));
            const glm::mat4 vp = cam.Camera.GetProjection() * glm::inverse(worldTransform);
            if (!IsFiniteMat4(vp) || IsIdentityMat4(vp))
                return false;
            outVP = vp;
            return true;
        }

        bool ResolveCameraViewProjection(const Scene& scene, glm::mat4& outVP)
        {
            if (scene.GetViewportWidth() == 0 || scene.GetViewportHeight() == 0)
                return false;
            // Picture mode's camera (#2183): people move where the player looks at them.
            if (const auto* picture = scene.GetPresentationOverride(); picture && picture->OwnView)
            {
                const f32 aspect = static_cast<f32>(scene.GetViewportWidth()) / static_cast<f32>(scene.GetViewportHeight());
                outVP = picture->Projection(aspect) * glm::inverse(picture->CameraTransform(scene));
                return IsFiniteMat4(outVP);
            }
            if (scene.IsRunning())
            {
                if (TryPrimaryCameraVP(scene, outVP))
                    return true;
                const glm::mat4& cached = scene.GetCameraViewProjection();
                if (IsFiniteMat4(cached) && !IsIdentityMat4(cached))
                {
                    outVP = cached;
                    return true;
                }
                return false;
            }
            const glm::mat4& cached = scene.GetCameraViewProjection();
            if (IsFiniteMat4(cached) && !IsIdentityMat4(cached))
            {
                outVP = cached;
                return true;
            }
            return TryPrimaryCameraVP(scene, outVP);
        }

        void ShowSymbol(Entity entity, Attention attention, bool visible)
        {
            auto& anchor = entity.GetComponent<UIWorldAnchorComponent>();
            auto& panel = entity.GetComponent<UIPanelComponent>();
            auto& image = entity.GetComponent<UIImageComponent>();
            const auto look = LookOf(visible ? attention : Attention::None);
            const bool shown = !look.Icon.empty();
            anchor.m_TargetEntity = shown ? entity.GetUUID() : UUID(0);
            panel.m_BackgroundColor = shown ? kSymbolPlate : glm::vec4(0.0f);
            panel.m_BorderColor = look.Color;
            panel.m_BorderWidth = shown ? 1.5f : 0.0f;
            image.m_Color = look.Color;
            if (image.m_IconName != look.Icon)
                image.m_IconName.assign(look.Icon);
        }

        // Where stations align in view, what costs guests most keeps its symbol, then the closer
        // station does.
        void PlaceSymbols(Scene& scene, World& world)
        {
            world.PlacedSymbols.Reset();
            world.SymbolCandidates.Reset();
            glm::mat4 cameraVP(1.0f);
            const bool seen = ResolveCameraViewProjection(scene, cameraVP);
            const glm::vec2 view(scene.GetViewportWidth(), scene.GetViewportHeight());
            const f32 side = SymbolSide(scene);
            for (const auto& [recordId, line] : world.Lines)
            {
                if (!line.Symbol)
                    continue;
                auto entity = *scene.TryGetEntityWithUUID(UUID(line.Symbol));
                entity.GetComponent<UIRectTransformComponent>().m_SizeDelta = glm::vec2(side);
                entity.GetComponent<UIPanelComponent>().m_CornerRadii = glm::vec4(side * 0.22f);
                const Attention attention = AttentionOf(line);
                if (attention == Attention::None || !seen)
                {
                    ShowSymbol(entity, attention, !seen);
                    continue;
                }
                ShowSymbol(entity, attention, false);
                const glm::vec3 worldPos = scene.ComputeWorldPosition(entity) + entity.GetComponent<UIWorldAnchorComponent>().m_WorldOffset;
                const glm::vec4 clip = cameraVP * glm::vec4(worldPos, 1.0f);
                if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w) || clip.w <= 0.0f)
                    continue;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) || !std::isfinite(ndc.z) || ndc.z < -1.0f || ndc.z > 1.0f)
                    continue;
                const glm::vec2 foot = glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * view;
                const glm::vec2 low = foot - glm::vec2(side * 0.5f, side), high = low + side;
                if (high.x < 0.0f || low.x > view.x || high.y < 0.0f || low.y > view.y)
                    continue;
                world.SymbolCandidates.Add(World::SymbolSlot{ recordId, line.Symbol, attention, clip.w, low, high });
            }
            // Fault before queue before wind before closed, as the enum counts.
            std::ranges::sort(world.SymbolCandidates, [](const World::SymbolSlot& a, const World::SymbolSlot& b)
                              {
                if (a.Shown != b.Shown)
                    return a.Shown > b.Shown;
                if (a.Depth < b.Depth)
                    return true;
                if (b.Depth < a.Depth)
                    return false;
                return a.Record < b.Record; });
            for (const auto& slot : world.SymbolCandidates)
            {
                const bool overlaps = std::ranges::any_of(world.PlacedSymbols, [&](const World::SymbolSlot& placed)
                                                          { return slot.Min.x < placed.Max.x + kSymbolGapPx && slot.Max.x + kSymbolGapPx > placed.Min.x &&
                                                                   slot.Min.y < placed.Max.y + kSymbolGapPx && slot.Max.y + kSymbolGapPx > placed.Min.y; });
                if (overlaps)
                    continue;
                ShowSymbol(*scene.TryGetEntityWithUUID(UUID(slot.Entity)), slot.Shown, true);
                world.PlacedSymbols.Add(slot);
            }
        }

        void CreateOwners(Scene& scene, Line& line, bool loadModels)
        {
            const auto anchor = glm::vec3(line.Rope.Points()[0].Position);
            const f32 thickness = CableThickness(line);
            // One linked record for both runs of a span. The active view
            // widens subpixel chords in the opaque vertex programs.
            const auto pieces = loadModels ? CablePieces(line) : TArray<TArray<InstanceData>>{};
            for (i32 piece = 0; piece < line.Cables; ++piece)
            {
                Ref<MeshSource> mesh;
                if (loadModels)
                    mesh = BakeStrandMesh(*MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube)->GetMeshSource(),
                                          { pieces[piece].GetData(), static_cast<sizet>(pieces[piece].Num()) }, anchor);
                auto& strand = Batch(scene, line.Owners, "Lift rope", { mesh, {} });
                strand.Instances.Add(MakeStrandInstance(glm::translate(glm::mat4(1), scene.AbsoluteToRebased(anchor)), thickness, kCable));
            }
            if (loadModels)
            {
                auto symbol = Owner(scene, line.Owners, "Lift station sign");
                line.Symbol = line.Owners.Last();
                const auto& s = line.Layout.Supports[0];
                symbol.GetComponent<TransformComponent>().Translation = scene.AbsoluteToRebased(glm::vec3(SupportFrame(line, s)[3]));
                auto& canvas = symbol.AddComponent<UICanvasComponent>();
                canvas.m_RenderMode = UICanvasRenderMode::ScreenSpaceOverlay;
                canvas.m_ScaleMode = UICanvasScaleMode::ConstantPixelSize;
                canvas.m_SortOrder = -10;
                auto& rect = symbol.AddComponent<UIRectTransformComponent>();
                rect.m_AnchorMin = { 0.0f, 0.0f };
                rect.m_AnchorMax = { 0.0f, 0.0f };
                rect.m_Pivot = { 0.5f, 1.0f };
                rect.m_SizeDelta = glm::vec2(kSymbolPx);
                auto& worldAnchor = symbol.AddComponent<UIWorldAnchorComponent>();
                worldAnchor.m_WorldOffset = kUp * (static_cast<f32>(s.Height) + PartsFor(line.Machine).StationCrown + kSymbolAboveStation);
                symbol.AddComponent<UIPanelComponent>();
                symbol.AddComponent<UIImageComponent>();
                ShowSymbol(symbol, Attention::None, false);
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
            for (i32 i = 0; i < line.Cables; ++i)
            {
                const auto rope = scene.TryGetEntityWithUUID(UUID(line.Owners[i]));
                if (!rope || !rope->HasComponent<InstancedMeshComponent>())
                    return false;
            }
            if (!line.Symbol)
                return true;
            const auto symbol = scene.TryGetEntityWithUUID(UUID(line.Symbol));
            return symbol && symbol->HasComponent<TransformComponent>() && symbol->HasComponent<UICanvasComponent>() &&
                   symbol->HasComponent<UIRectTransformComponent>() && symbol->HasComponent<UIWorldAnchorComponent>() &&
                   symbol->HasComponent<UIPanelComponent>() && symbol->HasComponent<UIImageComponent>();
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
            std::map<u64, StationPieces> models;
            for (auto& [record, line] : world.Lines)
            {
                const auto& parts = PartsFor(line.Machine);
                for (i32 end = 0; end < 2; ++end)
                {
                    auto& station = line.Stations[end];
                    station.Wheel.Reset();
                    const u64 asset = parts.StationAsset[end];
                    const auto [found, fresh] = models.try_emplace(asset);
                    if (fresh)
                        found->second = CutStation(asset, loadModels, WheelInStation(parts.StationRope), WheelRadius(line));
                    const auto place = [&](const PieceList& pieces, f32 key, const char* name, const glm::mat4& at, bool turns)
                    {
                        for (i32 piece = 0; piece < pieces.Meshes.Num(); ++piece)
                        {
                            auto& id = batches[{ asset, key + static_cast<f32>(piece) }];
                            auto& batch = group(id, 1, name, [&]()
                                                { return Look{ pieces.Meshes[piece], pieces.Paints[piece] }; });
                            // A house beside the snow without a shadow looks pasted on.
                            batch.CastShadows = true;
                            auto frame = at;
                            frame[3] -= origin;
                            const i32 slot = batch.Instances.Num();
                            batch.Instances.Add(MakeRopeInstance(static_cast<u64>(slot + 1), frame, glm::vec4(1)));
                            if (turns)
                                station.Wheel.Add({ id, slot });
                        }
                    };
                    place(found->second.Fixed, 1.0f, "Lift station", SupportFrame(line, SupportAt(line, end)), false);
                    place(found->second.Wheel, 1001.0f, "Lift station wheel", WheelFrame(line, end), true);
                }
                for (i32 i = 1; i + 1 < line.Layout.Supports.Num(); ++i)
                {
                    const auto& support = line.Layout.Supports[i];
                    const auto height = static_cast<f32>(support.Height);
                    auto& id = batches[{ parts.TowerAsset, height }];
                    auto& towers = group(id, 1, "Lift tower", [&]()
                                         { return RigidPart(parts.TowerAsset, loadModels, parts.Height, height); });
                    towers.CastShadows = true;
                    auto frame = SupportFrame(line, support);
                    frame[3] -= origin;
                    towers.Instances.Add(MakeRopeInstance(static_cast<u64>(towers.Instances.Num() + 1), frame, glm::vec4(1)));
                }
                const bool pays = !line.Machine.Aerial;
                const f32 cableTop = line.Tow ? kStrapTop : kDrumEnd;
                const f32 cableEnd = line.Tow ? kStrapEnd : kShankTop;
                auto& moving = batches[{ parts.CarrierAsset, 0.0f }];
                auto& carriers = group(moving, line.Grips.Num(), line.Tow ? "Rope bindings" : "Lift carriers",
                                       [&]()
                                       { return pays ? RigidPiece(parts.CarrierAsset, loadModels, -cableTop, 1.0f) : RigidPart(parts.CarrierAsset, loadModels); });
                // Somebody in the air throws the shadow of a person in a chair, not of a person.
                carriers.CastShadows = line.Machine.Aerial;
                line.Moving = moving;
                line.FirstCarrier = carriers.Instances.Num();
                carriers.Instances.SetNum(line.FirstCarrier + line.Grips.Num());
                line.Drawn = {};
                for (i32 piece = 0; pays && piece < 2; ++piece)
                {
                    // Every line of a type adds as many to each of the three, so the slots agree.
                    auto& id = batches[{ parts.CarrierAsset, static_cast<f32>(piece + 1) }];
                    auto& drawn = group(id, line.Grips.Num(), "Lift carriers", [&]()
                                        { return piece == 0 ? RigidPiece(parts.CarrierAsset, loadModels, -cableEnd, -cableTop)
                                                            : RigidPiece(parts.CarrierAsset, loadModels, -100.0f, -cableEnd); });
                    line.Drawn[piece] = id;
                    drawn.Instances.SetNum(line.FirstCarrier + line.Grips.Num());
                }
            }
        }

        // A chair passes the wheels of a tower a hand's width from it: measured on the models, a single chair
        // touches them two degrees towards the tower, a double chair three. So beside a tower the wind moves it
        // that way one degree at most, and all it likes away from it.
        f32 ClearOfTowers(const Line& line, const glm::mat4& frame, f32 roll)
        {
            constexpr f32 kBeside = 0.0175f;
            constexpr f32 kNear = 3.0f; // metres along the line from the tower
            constexpr f32 kFree = 12.0f;
            const glm::vec3 grip(frame[3]);
            const f64 along = glm::dot(glm::dvec2(grip.x, grip.z) - line.Layout.Bottom, line.Layout.Direction());
            f64 nearest = kFree;
            for (i32 i = 1; i + 1 < line.Layout.Supports.Num(); ++i)
                nearest = std::min(nearest, std::abs(line.Layout.Supports[i].Distance - along));
            if (nearest >= kFree)
                return roll;
            // The towers stand between the two ropes. A positive roll takes the chair, which hangs, along +X.
            const auto middle = line.Layout.PointAt(along);
            const f32 inwards = glm::dot(glm::vec3(static_cast<f32>(middle.x) - grip.x, 0.0f, static_cast<f32>(middle.y) - grip.z), glm::vec3(frame[0])) < 0.0f ? -1.0f : 1.0f;
            const f32 bound = glm::mix(kBeside, 0.1f, glm::smoothstep(kNear, kFree, static_cast<f32>(nearest)));
            return inwards * std::min(inwards * roll, bound);
        }

        // Metres of rope between two carriers: the same at every speed, and so is their number.
        f64 PitchOf(const Line& line)
        {
            return line.Drive.RopeSpeedMm * 0.001 * line.Drive.IntervalMs * 0.001;
        }

        // The start swing is on the drive's clock, `displayed`. The wind is the
        // scene's, on the scene's clock: a chair answers the gust that bends the
        // trees below it, at every game speed.
        f32 GripRoll(const Line& line, i32 id, const glm::mat4& frame, f64 displayed, const WindField& wind)
        {
            const f32 t = static_cast<f32>(std::max(0.0, displayed - line.Started));
            const auto velocity = wind.VelocityAt(glm::vec3(frame[3]));
            const f32 lateral = glm::dot(velocity, glm::vec3(frame[0])) * kChairLean;
            const f32 start = 0.04f * std::sin(3.0f * t) * std::exp(-0.7f * t);
            const f32 bound = std::min(line.SwingLimit, 0.1f);
            const f32 target = std::clamp(lateral + start, -bound, bound);
            // Wind may have reversed during the hold. Ease out of
            // the frozen pose over the first second of the restart.
            return t < 1.0f && !line.HeldRoll.IsEmpty()
                       ? glm::mix(line.HeldRoll[id], target, glm::smoothstep(0.0f, 1.0f, t))
                       : target;
        }

        // The cable answers the gust in the middle of each span. It eases out of
        // the pose it was held in as its chairs do.
        void SwayCable(Line& line, f64 displayed, bool stopped, const WindField& wind)
        {
            const auto& supports = line.Hung.Supports;
            const f32 t = static_cast<f32>(std::max(0.0, displayed - line.Started));
            const glm::vec3 across(Across(line));
            line.Sway.SetNumZeroed(supports.Num());
            for (i32 span = 1; span < supports.Num(); ++span)
            {
                const auto& a = supports[span - 1];
                const auto& b = supports[span];
                const auto middle = line.Layout.PointAt(0.5 * (a.Distance + b.Distance));
                const glm::vec3 position(middle.x, 0.5 * (a.Ground + a.Height + b.Ground + b.Height), middle.y);
                const f32 lean = glm::dot(wind.VelocityAt(position), across) * kCableLean;
                f32 sway = stopped ? 0.0f : std::tan(std::clamp(lean, -line.SwingLimit, line.SwingLimit));
                if (!stopped && t < 1.0f && !line.HeldSway.IsEmpty())
                    sway = glm::mix(line.HeldSway[span], sway, glm::smoothstep(0.0f, 1.0f, t));
                line.Sway[span] = sway;
            }
        }

        // Reconstruct the nearest dispatch epoch from the saved millisecond
        // remainder. The simulation deliberately stores no revolution count.
        void Advance(Line& line, const Lifts::Lift* lift, f64 now, f64 displayed, f64 testStart, const WindField& wind)
        {
            const auto& machine = line.Machine;
            const f64 speed = machine.RopeSpeedMm * 0.001;
            const f64 pitch = PitchOf(line);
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
            {
                line.HeldRoll.SetNumZeroed(grips.Count());
                line.HeldSway.SetNumZeroed(line.Layout.Supports.Num());
            }
            else if (stopped && line.Started >= 0.0 && line.SwingLimit > 0.0f)
            {
                line.HeldRoll.Reset();
                line.HeldRoll.Reserve(line.Grips.Num());
                for (const auto& grip : line.Grips)
                    line.HeldRoll.Add(std::atan2(grip[0].y, grip[1].y));
                line.HeldSway = line.Sway;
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
            if (line.SwingLimit > 0.0f)
                SwayCable(line, displayed, stopped, wind);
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
                    const glm::dvec3 rest(frame[3]);
                    frame = glm::rotate(frame, ClearOfTowers(line, frame, GripRoll(line, id, frame, displayed, wind)), glm::vec3(0, 0, 1));
                    // The chair hangs from the cable where the wind holds it.
                    frame[3] = glm::vec4(glm::vec3(SwayedSpan(line, SpanAt(line, rest), rest)[3]) + glm::vec3(rest), 1.0f);
                }
                line.Grips[id] = frame;
            }
        }

        // Dispatch floors the pass second. Choose the closest actual pass
        // instead of putting the skier at a separately interpolated position.
        void PlaceRider(World& world, Line& line, const Lifts::Rider& rider, f64 age, u32 seat, f64 delivery, const Construction::GroundHeightQuery& ground)
        {
            const f64 speed = line.Machine.RopeSpeedMm * 0.001;
            const f64 pitch = PitchOf(line);
            const i32 count = line.Grips.Num();
            if (count == 0)
                return;
            const auto cycles = static_cast<i64>(std::round((speed * age - line.Travel) / pitch));
            const i32 id = static_cast<i32>((cycles % count + count) % count);
            RiderPose pose;
            pose.Lift = line.Lift;
            pose.Seat = seat;
            pose.Delivery = delivery;
            const f32 across = line.Tow ? 0.29f : (line.Machine.CarrierCapacity > 1 ? (seat == 0 ? -0.28f : 0.28f) : 0.0f);
            // Chair clip pelvis 0.595 above the root, slats 1.89 below the grip.
            const f32 forward = line.Bottom.CarrierForward;
            // Compare distance from this dispatch before wrapping to the
            // carrier ID. Just below zero is the bottom of the lift, even
            // though the wrapped arc is nearly a full circuit.
            const f64 distance = line.Travel + static_cast<f64>(cycles) * pitch;
            const f64 topDistance = line.Rope.Outgoing() / line.ArcScale;
            pose.Since = distance / speed;
            // By the carrier itself: `age` can be off by part of a second after a tick.
            if (pose.Since >= 0.0 && pose.Since < line.LastBoarded)
            {
                line.LastBoarded = pose.Since;
                line.LastGrip = id;
            }
            pose.FromTop = static_cast<f32>((distance - topDistance) * line.ArcScale) + forward;
            if (line.Bottom.Type == LiftBoarding::Kind::TBar)
            {
                // Drawn down to its riders as it comes past them, wound in behind them at the top.
                const f32 down = LiftBoarding::BarDrawn(static_cast<f32>(distance * line.ArcScale)) *
                                 (1.0f - LiftBoarding::Ease((pose.FromTop - line.Top.Release) / kBarUpMetres));
                line.DrawnDown[id] = std::max(line.DrawnDown[id], down);
            }
            if (line.Machine.Aerial)
            {
                // It takes the weight as the rider sits down, and is rid of it as they get up.
                const f32 reach = line.Bottom.TakeReach();
                const f32 along = static_cast<f32>(distance * line.ArcScale) + forward;
                const f32 on = std::clamp((along - (line.Bottom.Mark.z - reach)) / (2.0f * reach), 0.0f, 1.0f);
                const f32 off = (pose.FromTop - line.Top.Release) / (static_cast<f32>(speed * line.ArcScale) * LiftBoarding::kGetOffSeconds);
                line.Loaded[id] = std::max(line.Loaded[id], LiftBoarding::Ease(on) * (1.0f - LiftBoarding::Ease(off)));
            }
            if (distance >= topDistance)
            {
                // The carrier goes round without it: it is on the station's own way out.
                const auto moment = LiftBoarding::Leaving(line.Top, line.Machine.CarrierCapacity, seat, (pose.FromTop - line.Top.Release) / (speed * line.ArcScale));
                pose.Transform = glm::rotate(glm::translate(glm::mat4(1.0f), line.Stations[1].PointAt(moment.Place, line.Yaw)), line.Yaw + moment.Place.Yaw, kUp);
            }
            else
            {
                ++line.Occupied;
                pose.Grip = id;
                pose.Seated = line.Machine.Aerial;
                pose.Transform = glm::translate(line.Grips[id], glm::vec3(across, pose.Seated ? -kSeatDrop : 0.0f, forward));
            }
            if (!line.Machine.Aerial && pose.Grip >= 0)
            {
                const glm::vec3 root(pose.Transform[3]);
                const glm::vec3 way(std::sin(line.Yaw), 0.0f, std::cos(line.Yaw));
                const auto height = [&](f32 further)
                {
                    const glm::vec3 at = root + way * further;
                    const auto snow = ground ? ground({ at.x, at.z }) : std::nullopt;
                    return snow ? *snow : GroundAt(line, at);
                };
                pose.Transform[3].y = height(0.0f);
                // Leaning back with the slope the hand and the hips stay where the carrier has them,
                // so the skis are that much ahead, on the snow there.
                const f32 hold = line.Tow ? kHandleMetres : kBarMetres;
                const auto stand = [&](f32 at, std::optional<f32> rise)
                { return StandOn([&](f32 further)
                                 { return height(at + further); }, rise); };
                const f32 below = stand(0.0f, std::nullopt).Rise;
                const f32 up = glm::dot(root - line.Stations[0].Origin, way) - line.Bottom.Mark.z - line.Bottom.TakeReach();
                const f32 upright = LiftBoarding::UprightOnTow(up, line.Top.Release - pose.FromTop);
                const f32 rise = stand(hold * std::sin(LiftBoarding::LeanOf(below, upright)), std::nullopt).Rise;
                // How far ahead depends on the rise: on the snow there with this one, not with that of another place.
                const auto footing = [&](f32 at)
                { return stand(at, rise); };
                pose.Snow = glm::normalize(glm::vec3(-way.x * rise, 1.0f, -way.z * rise));
                pose.Upright = upright;
                const f32 ahead = std::sin(LiftBoarding::LeanOf(rise, pose.Upright)) * hold;
                const f32 skis = footing(ahead).Height;
                pose.Ahead = way * ahead + glm::vec3(0.0f, skis - pose.Transform[3].y, 0.0f);
                if (line.Tow)
                {
                    // The rope climbs away from its station and the hand does not: the strap pays out from
                    // where the hand closes on the handle (0.48 of the take, skier_motion.py) to the release.
                    const f32 reach = line.Bottom.TakeReach();
                    const f32 taken = (static_cast<f32>(distance * line.ArcScale) + forward - (line.Bottom.Mark.z - reach)) / (2.0f * reach);
                    line.DrawnDown[id] = LiftBoarding::Ease(taken / 0.48f) * (1.0f - LiftBoarding::Ease((pose.FromTop - line.Top.Release) / kBarUpMetres));
                    line.HandAt[id] = skis + std::cos(LiftBoarding::LeanOf(rise, pose.Upright)) * hold;
                }
            }
            // Off one lift and on the next inside a tick (#2191): the later ride is the one it is on.
            if (const auto [ridden, first] = world.Riders.try_emplace(rider.Id, pose); !first && ridden->second.Delivery <= delivery)
                ridden->second = pose;
            // Who rode on which side stays known a while after the lift has handed them back: of two
            // rides that end inside a tick the later one, whichever lift comes first here.
            if (pose.FromTop >= line.Top.Release)
            {
                const World::Seat own{ line.Lift, seat, delivery };
                if (const auto [known, first] = world.Seats.try_emplace(rider.Id, own); !first && known->second.Delivery <= delivery)
                    known->second = own;
            }
        }

        // Places everybody who is on the lift at the shown instant. Returns how many of those
        // in its queue at the last tick, or joining it since, have boarded.
        u32 Board(World& world, Line& line, const Lifts::Lift& lift, std::span<const LiftBoarding::Joiner> joining, f64 now, bool disruption,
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
                    PlaceRider(world, line, front, line.RiderTime - known->Pass, known->Seat, delivery, ground);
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
                    if (pass < nominal)
                        line.Delayed.insert_or_assign(rider.Id, Line::Boarding{ pass, rider.Since, seat });
                    PlaceRider(world, line, rider, line.RiderTime - pass, seat, delivery, ground);
                }
                begin = end;
            }

            // Between ticks project the seats of those who wait in the FIFO, and
            // of those known to join it (LookAhead), using the machine's loading
            // credit. The next tick replaces every prediction with the actual passengers.
            // A hold keeps seats already shown boarding until the next tick.
            const f64 elapsed = line.RiderTime - now;
            if (line.Status.State == Lifts::LiftState::TestRun || elapsed <= 0.0)
                return 0;
            u32 credit = lift.LoadCredit;
            // Match Dispatch's integer milliseconds and whole-second
            // delivery. Only the grip selection uses the exact pass time.
            const u64 first = machine.IntervalMs - lift.CarrierPhaseMs % machine.IntervalMs;
            // Later projected passes cannot overtake earlier ones on this
            // machine. Only the last existing rider can delay them.
            const u64 last = lift.OnLine() > 0 ? lift.Line.Last().Since : 0;
            const u32 waiting = lift.QueueLength() + static_cast<u32>(joining.size());
            u32 gone = 0;
            for (u64 ms = first; gone < waiting; ms += machine.IntervalMs)
            {
                const f64 pass = now + static_cast<f64>(ms) / 1000.0;
                if (pass > line.RiderTime)
                    break;
                const u64 nominal = static_cast<u64>(now) + ms / 1000 + ride;
                const u64 delivery = std::max(last, nominal);
                // Dispatch records only successful boardings for this pass.
                u32 boarded = 0;
                for (u32 slot = 0; slot < machine.CarrierCapacity && gone < waiting; ++slot)
                {
                    const auto front = LiftBoarding::InLine(lift, joining, gone);
                    if (front.Since * 1'000 >= static_cast<u64>(now) * 1'000 + ms)
                        break;
                    credit += disruption ? machine.LoadingPercent[static_cast<u32>(front.Level)] : 100u;
                    if (credit < 100)
                        continue;
                    credit -= 100;
                    // A tie obscures the seat group but adds no waiting time.
                    if (nominal <= last)
                        line.Delayed.insert_or_assign(front.Id, Line::Boarding{ pass, delivery, boarded });
                    PlaceRider(world, line, front, line.RiderTime - pass, boarded, static_cast<f64>(delivery), ground);
                    ++boarded;
                    ++gone;
                }
            }
            line.Queue -= std::min(line.Queue, gone);
            return gone;
        }

        void Publish(Scene& scene, Line& line)
        {
            const glm::vec4 origin(scene.RebasedToAbsolute(glm::vec3(0)), 0);
            auto moving = *scene.TryGetEntityWithUUID(UUID(line.Moving));
            auto& carriers = moving.GetComponent<InstancedMeshComponent>();
            std::array<InstancedMeshComponent*, 2> drawn{};
            for (sizet piece = 0; piece < drawn.size(); ++piece)
            {
                if (line.Drawn[piece])
                    drawn[piece] = &scene.TryGetEntityWithUUID(UUID(line.Drawn[piece]))->GetComponent<InstancedMeshComponent>();
            }
            const auto write = [&](InstancedMeshComponent& batch, i32 index, glm::mat4 transform, glm::vec4 tint)
            {
                transform[3] -= origin;
                auto& list = batch.Instances;
                list[index] = MakeRopeInstance(static_cast<u64>(index + 1), transform, tint);
            };
            const auto& anchor = line.Rope.Points()[0].Position;
            for (i32 span = 1; span < line.Cables; ++span)
            {
                auto& cable = scene.TryGetEntityWithUUID(UUID(line.Owners[span]))->GetComponent<InstancedMeshComponent>();
                const auto rest = glm::translate(glm::mat4(1), scene.AbsoluteToRebased(glm::vec3(anchor)));
                // Read from the list itself every frame: the one member keeps its
                // ID, so there is no cache to invalidate.
                cable.Instances[0] = MakeStrandInstance(rest * glm::mat4(SwayedSpan(line, span, anchor)), CableThickness(line), kCable);
            }
            const auto state = line.Status.State;
            const bool stopped = state == Lifts::LiftState::Stopped;
            const bool testing = state == Lifts::LiftState::TestRun;
            for (i32 i = 0; i < line.Grips.Num(); ++i)
            {
                auto frame = line.Grips[i];
                if (line.Machine.Aerial)
                {
                    const f32 hangs = glm::mix(kHangsEmpty, kHangsLoaded, line.Loaded.IsValidIndex(i) ? line.Loaded[i] : 0.0f);
                    frame = glm::rotate(glm::rotate(frame, -hangs, glm::vec3(1, 0, 0)), std::numbers::pi_v<f32>, kUp);
                }
                else
                {
                    const f32 held = line.DrawnDown.IsValidIndex(i) ? line.DrawnDown[i] : 0.0f;
                    const f32 cableTop = line.Tow ? kStrapTop : kDrumEnd;
                    const f32 cableEnd = line.Tow ? kStrapEnd : kShankTop;
                    f32 paid = 0.0f;
                    if (line.Tow)
                    {
                        // Where a station's level ground ends the snow comes within a hand's height of the low
                        // rope: the strap is taken up and the handle is held right at the rope.
                        if (held > 0.0f && line.HandAt.IsValidIndex(i))
                            paid = std::max(held * (frame[3].y - kHandleDrop - line.HandAt[i]), -kHandleDrop);
                    }
                    else
                    {
                        // Behind its riders the bar is 0.83 m above the snow. With nobody on it, it is
                        // wound in, going up as well as coming back: who missed one shows.
                        // On a steep side slope either rope can be too low for that. Then the shank
                        // slides up behind the drum and the cable shrinks to nothing, not below.
                        const f32 full = frame[3].y - GroundAt(line, glm::vec3(frame[3])) - 0.83f - kBarDrop;
                        paid = glm::mix(std::min(full, 0.0f), full, held);
                        if (line.Handed.Grip == i && line.Handed.Weight > 0.0f)
                        {
                            // Turned about the grip and paid out so that its end is in the hand.
                            const glm::vec3 to = glm::transpose(glm::mat3(frame)) * (line.Handed.End - glm::vec3(frame[3]));
                            constexpr f32 out = LiftBoarding::kBarEndAcross;
                            const f32 down = std::sqrt(std::max(to.x * to.x + to.y * to.y - out * out, 0.0f));
                            const f32 roll = std::remainder(std::atan2(to.y, to.x) - std::atan2(-down, -out), 2.0f * std::numbers::pi_v<f32>);
                            frame = glm::rotate(frame, line.Handed.Weight * roll, glm::vec3(0, 0, 1));
                            paid = glm::mix(paid, down - kBarDrop - kBarEndDroop, line.Handed.Weight);
                        }
                    }
                    auto cable = glm::translate(frame, glm::vec3(0, -cableTop, 0));
                    cable = glm::scale(cable, glm::vec3(1, std::max(0.01f, 1.0f + paid / (cableEnd - cableTop)), 1));
                    write(*drawn[0], line.FirstCarrier + i, glm::translate(cable, glm::vec3(0, cableTop, 0)), glm::vec4(1));
                    write(*drawn[1], line.FirstCarrier + i, glm::translate(frame, glm::vec3(0, -paid, 0)), glm::vec4(1));
                }
                write(carriers, line.FirstCarrier + i, frame, glm::vec4(1));
            }
            carriers.InvalidateMergedCache();
            for (auto* piece : drawn)
            {
                if (piece)
                    piece->InvalidateMergedCache();
            }
            const auto angle = static_cast<f32>(std::remainder(-line.Travel * line.ArcScale / WheelRadius(line), 2.0 * std::numbers::pi));
            for (i32 end = 0; end < 2; ++end)
            {
                const auto wheel = WheelFrame(line, end);
                for (const auto& part : line.Stations[end].Wheel)
                {
                    auto& batch = scene.TryGetEntityWithUUID(UUID(part.Owner))->GetComponent<InstancedMeshComponent>();
                    write(batch, part.Slot, glm::rotate(wheel, angle, kUp), glm::vec4(1));
                    batch.InvalidateMergedCache();
                }
            }
        }

        // What one picture may do for the queues: one of them, or the groups at the ends of four.
        constexpr u32 kQueueWork = 4, kFitWork = 4, kWaitWork = 1;

        struct QueueWork
        {
            World* Of = nullptr;
            u32 Left = ~0u;
            bool Done = false; // something was laid

            [[nodiscard]] bool Take(u32 work)
            {
                if (Left < work)
                    return false;
                Left -= work;
                return Done = true;
            }
        };

        // PlanQueues; with `work` what is new is kept, and where there is more to do than it allows nothing comes back.
        std::vector<LiftBoarding::Valley> Plan(const World& world, std::span<const LiftBoarding::KeepOut> keepOut, std::span<const LiftBoarding::KeepOut> aprons,
                                               std::span<const LiftBoarding::Area> buildings, const LiftBoarding::Area* added, QueueWork* work);

        // Where the queues are, for what is built now. Where that may take some pictures the one in which it was built does
        // nothing for it, and neither does the one in which the people move: both have enough to do.
        void LayQueues(World& world, u64 wanted)
        {
            const bool built = std::exchange(world.QueueWanted, wanted) != wanted;
            const bool gradual = world.Gradual && !world.Laid.empty();
            QueueWork work{ &world, !gradual ? ~0u : built ? 0u
                                                           : kQueueWork };
            auto laid = Plan(world, world.KeepOut, world.Aprons, world.Buildings, nullptr, &work);
            world.Laying = laid.empty() || (gradual && work.Done);
            if (world.Laying)
                return;
            world.QueueKey = wanted;
            std::erase_if(world.Laid, [&](const auto& one)
                          { return std::ranges::find(world.Drawn, one.first) == world.Drawn.end(); });
            for (i32 i = 0; i < world.Drawn.Num(); ++i)
            {
                Line& line = world.Lines.at(world.Drawn[i]);
                auto& queue = laid[static_cast<sizet>(i)];
                const auto same = [](const auto& a, const auto& b, sizet count)
                { return count == 0 || std::memcmp(a, b, count * sizeof(*a)) == 0; };
                if (line.QueueKey == 0 || line.Bottom.Queue.Count != queue.Queue.Count || line.Bottom.Nearby.Num() != queue.Nearby.Num() ||
                    !same(line.Bottom.Queue.Points.data(), queue.Queue.Points.data(), queue.Queue.Count) ||
                    !same(line.Bottom.Nearby.GetData(), queue.Nearby.GetData(), static_cast<sizet>(queue.Nearby.Num())))
                    line.GroundRevision = ~0ull;
                line.Bottom = std::move(queue);
                line.QueueKey = world.QueueKey;
            }
        }

        // Where people move and where they stand, once a layout.
        void PlanStations(Line& line)
        {
            const auto& parts = PartsFor(line.Machine);
            line.Yaw = static_cast<f32>(line.Layout.Heading());
            for (i32 end = 0; end < 2; ++end)
            {
                const auto& support = SupportAt(line, end);
                auto& station = line.Stations[end];
                station.Origin = glm::vec3(SupportFrame(line, support)[3]);
                if (std::abs(static_cast<f32>(support.Height) - parts.StationRope) > kStationRopeAgrees)
                    OLO_ERROR("[Kestrel] A lift carries its rope {} m above the ground at a station whose model has its wheel at {} m: the rope misses the wheel. "
                              "StationRopeHeightMetres of its type must be the model's",
                              support.Height, parts.StationRope);
            }
            line.Bottom = LiftBoarding::PlanValley(line.Machine, 0.5f * line.Gauge);
            line.QueueKey = 0; // LayQueues, when every lift has its stations
            line.Top = LiftBoarding::PlanSummit(line.Machine, 0.5f * line.Gauge);
            // Seen from above, that is a set way from the wheel. The rope may climb on it.
            const f64 way = line.Bottom.Mark.z + line.Bottom.TakeReach() - line.Bottom.CarrierForward;
            const glm::vec3 wheel(line.Rope.Grip(0.0)[3]);
            f64 low = 0.0;
            f64 high = std::min(4.0 * way, line.Rope.Outgoing());
            for (u32 step = 0; step < 40; ++step)
            {
                const f64 middle = 0.5 * (low + high);
                const glm::vec3 offset = glm::vec3(line.Rope.Grip(middle)[3]) - wheel;
                (glm::length(glm::vec2(offset.x, offset.z)) < way ? low : high) = middle;
            }
            line.TakenAt = high;
        }

        // The snow at both stations and under the queue. Read again after every
        // construction edit: a run graded past a station moves it.
        void ReadStationGround(const Scene& scene, const KestrelConstructionComponent& site, Line& line, f32 behind)
        {
            const auto read = [&](const Construction::GroundHeightQuery& ground)
            {
                for (i32 end = 0; end < 2; ++end)
                {
                    auto& station = line.Stations[end];
                    auto& grid = station.Ground;
                    constexpr f32 reach = 18.0f;
                    // A folded queue stands farther to one side, and one that lies askew also farther up.
                    f32 left = -reach, aside = reach, up = reach;
                    if (end == 0)
                    {
                        constexpr f32 beside = 6.0f;
                        const auto cover = [&](glm::vec2 at)
                        {
                            left = std::min(left, std::floor(at.x - beside));
                            aside = std::max(aside, std::ceil(at.x + beside));
                            up = std::max(up, std::ceil(at.y + beside));
                        };
                        for (const auto& point : std::span(line.Bottom.Queue.Points).first(line.Bottom.Queue.Count))
                            cover({ point.At.x, point.At.z });
                        for (const glm::vec3& place : std::span(line.Bottom.Nearby.GetData(), line.GroundNearby))
                            cover({ place.x, place.y });
                    }
                    grid.Step = 2.0f;
                    grid.First = { left, end == 0 ? -behind : -reach };
                    // The levelled ground (#2157) ends in an edge a few metres from the wheel, along the
                    // line and beside it, which readings two metres apart cut off by a hand's width.
                    grid.Aside = 1.0f;
                    grid.Across = static_cast<i32>(std::lround((aside - left) / grid.Aside)) + 1;
                    grid.Coarse = static_cast<i32>(std::lround((-reach - grid.First.y) / grid.Step));
                    grid.Down = grid.Coarse + static_cast<i32>(std::lround(static_cast<f32>(GroundGrid::kFine) * (reach + up) / grid.Step)) + 1;
                    grid.Heights.SetNum(grid.Across * grid.Down);
                    const f32 c = std::cos(line.Yaw), s = std::sin(line.Yaw);
                    const auto heightAt = [&](f32 x, f32 z) -> std::optional<f32>
                    {
                        return ground ? ground(glm::vec2(station.Origin.x + x * c + z * s, station.Origin.z - x * s + z * c)) : std::nullopt;
                    };
                    for (i32 column = 0; column < grid.Across; ++column)
                    {
                        const f32 x = grid.ColumnX(column);
                        // From the station outwards. Past the edge of the land it goes on level,
                        // at the height the edge itself has.
                        f32 shown = station.Origin.y;
                        f32 land = 0.0f;
                        bool onLand = false;
                        for (i32 row = grid.Down; row-- > 0;)
                        {
                            const f32 z = grid.RowZ(row);
                            if (const auto height = heightAt(x, z))
                            {
                                shown = *height;
                                land = z;
                                onLand = true;
                            }
                            else if (std::exchange(onLand, false))
                            {
                                f32 beyond = z;
                                for (i32 halving = 0; halving < 10; ++halving)
                                {
                                    const f32 middle = 0.5f * (land + beyond);
                                    if (const auto edge = heightAt(x, middle))
                                    {
                                        shown = *edge;
                                        land = middle;
                                    }
                                    else
                                        beyond = middle;
                                }
                            }
                            grid.Heights[row * grid.Across + column] = shown;
                        }
                    }
                }
            };
            if (!Construction::WithDrawnHeights(scene, site, read).Accepted)
                read({});
        }

        // The camera's place in the world, or nothing where there is none to ask
        // (the headless tests) or it has no place (an orthographic view).
        std::optional<glm::vec3> CameraPosition(const Scene& scene)
        {
            if (const auto* picture = scene.GetPresentationOverride(); picture && picture->OwnView)
                return ShownView::Eye(scene);
            glm::mat4 view(1.0f);
            if (!ResolveCameraViewProjection(scene, view))
                return std::nullopt;
            // The one point a perspective projection sends to x = y = w = 0.
            const glm::vec4 eye = glm::inverse(view) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
            if (!std::isfinite(eye.w) || std::abs(eye.w) < 1e-9f)
                return std::nullopt;
            const glm::vec3 position = glm::vec3(eye) / eye.w;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
                return std::nullopt;
            return scene.RebasedToAbsolute(position);
        }

        // The operator, while the lift takes riders. A lift the test fixtures run
        // without staff has nobody to show.
        void ShowAttendant(World& world, Line& line, const Lifts::Lift& lift)
        {
            if (!line.Near || lift.OperatorSlot == 0 || !Lifts::ServesQueue(line.Status.State))
                return;
            f64 until = 1.0e9;
            for (const auto& departure : line.Leaving)
            {
                if (departure.Pass > line.RiderTime)
                    until = std::min(until, departure.Pass - line.RiderTime);
            }
            Attendant attendant;
            attendant.Lift = lift.Id;
            const LiftBoarding::Stance stance{ line.Bottom.Attendant, line.Bottom.AttendantFloor, 0.0f };
            attendant.Position = line.Stations[0].PointAt(stance, line.Yaw);
            attendant.Snow = line.Stations[0].NormalAt(stance, line.Yaw);
            attendant.Yaw = line.Yaw + line.Bottom.AttendantYaw;
            // The carriers come one place further round each time, and so does what is done after them.
            attendant.Doing = LiftBoarding::AttendantDuty(line.Bottom, line.LastBoarded, until, line.RiderTime, static_cast<u64>(std::max(line.LastGrip, 0)));
            if (attendant.Doing.What == LiftBoarding::Duty::Work::HandsBar && line.LastGrip >= 0)
            {
                // The clip's hand goes one way; what differs from station to station (the snow under the bar and
                // under the attendant, the wind in the cable) is made up for by the bar.
                const auto held = LiftBoarding::BarInHand(attendant.Doing.Share);
                GuestCrowd::Proxy body;
                body.Position = attendant.Position;
                body.Yaw = attendant.Yaw;
                body.Ground = attendant.Snow;
                body.Upright = 1.0f;
                line.Handed = { line.LastGrip, GuestCrowd::BodyPoint(body, held.End), held.Weight };
            }
            world.Attendants.Add(attendant);
        }
    } // namespace

    f32 GaugeOf(const Lifts::Machine& machine)
    {
        return PartsFor(machine).Gauge;
    }

    std::vector<LiftBoarding::Valley> PlanQueues(const World& world, std::span<const LiftBoarding::KeepOut> keepOut, std::span<const LiftBoarding::KeepOut> aprons,
                                                 std::span<const LiftBoarding::Area> buildings, const LiftBoarding::Area* added)
    {
        return Plan(world, keepOut, aprons, buildings, added, nullptr);
    }

    namespace
    {
        std::vector<LiftBoarding::Valley> Plan(const World& world, std::span<const LiftBoarding::KeepOut> keepOut, std::span<const LiftBoarding::KeepOut> aprons,
                                               std::span<const LiftBoarding::Area> buildings, const LiftBoarding::Area* added, QueueWork* work)
        {
            struct Place
            {
                const Line* Of = nullptr;
                glm::vec2 Ahead, Bottom, Top;
            };
            std::vector<Place> places;
            std::vector<LiftBoarding::Valley> out;
            for (const u64 id : world.Drawn)
            {
                const Line& line = world.Lines.at(id);
                places.push_back({ &line, glm::vec2(line.Layout.Direction()), glm::vec2(line.Layout.Bottom), glm::vec2(line.Layout.Top) });
                out.push_back(LiftBoarding::PlanValley(line.Machine, 0.5f * line.Gauge));
            }
            const auto all = [](const TArray<LiftBoarding::KeepOut>& some)
            { return std::span(some.GetData(), static_cast<sizet>(some.Num())); };
            // Off the roads, buildings and pistes of today, and off the lifts beside it. They are laid in the order the lifts
            // were built, and each keeps off those before it.
            std::vector<sizet> moved;
            const auto known = [&](sizet i) -> const World::LaidQueue*
            {
                const auto found = world.Laid.find(world.Drawn[static_cast<i32>(i)]);
                return found == world.Laid.end() ? nullptr : &found->second;
            };
            const auto stays = [&](sizet i)
            {
                const Line& line = *places[i].Of;
                constexpr f32 kBeside = 2.0f * LiftBoarding::kQueueRoom + 60.0f;
                if (!added || world.QueueKey == 0 || line.QueueKey != world.QueueKey || !line.Bottom.Ends ||
                    std::ranges::any_of(moved, [&](sizet other)
                                        { return glm::distance(places[other].Bottom, places[i].Bottom) < kBeside; }))
                    return false;
                const LiftBoarding::KeepOut house = LiftBoarding::Solid(*added);
                const glm::vec2 ahead = places[i].Ahead, right(ahead.y, -ahead.x);
                const auto toWorld = [&](const glm::vec3& at)
                { return places[i].Bottom + at.x * right + at.z * ahead; };
                const auto& queue = line.Bottom.Queue;
                for (u32 point = 1; point < queue.Count; ++point)
                {
                    // Somewhat more than half the width of one.
                    if (house.Crosses(toWorld(queue.Points[point - 1].At), toWorld(queue.Points[point].At), 2.3f))
                        return false;
                }
                return true;
            };
            for (sizet i = 0; i < places.size(); ++i)
            {
                const Place& mine = places[i];
                if (stays(i))
                {
                    out[i] = mine.Of->Bottom;
                    LiftBoarding::KeepHouses(out[i], mine.Bottom, mine.Ahead, buildings);
                    continue;
                }
                moved.push_back(i);
                TArray<LiftBoarding::KeepOut> around;
                around.Append(keepOut.data(), static_cast<i32>(keepOut.size()));
                for (sizet j = 0; j < places.size(); ++j)
                {
                    const Place& other = places[j];
                    // Two can begin at one place, and one where another ends: there is no way off that one.
                    constexpr f32 kOnePlace = 5.0f, kBeside = 2.0f * LiftBoarding::kQueueRoom + 60.0f;
                    if (const f32 away = glm::distance(other.Bottom, mine.Bottom); i != j && away > kOnePlace && away < kBeside)
                        LiftBoarding::AddKeepOuts(out[j], other.Bottom, other.Ahead, j < i, around);
                    if (const f32 away = glm::distance(other.Top, mine.Bottom); i != j && away > kOnePlace && away < kBeside)
                        LiftBoarding::AddKeepOuts(other.Of->Top, other.Top, other.Ahead, around);
                }
                const u64 key = LiftBoarding::FitKey(out[i], mine.Bottom, mine.Ahead, all(around), aprons);
                if (const auto* before = known(i); before && before->FitKey == key)
                    LiftBoarding::TakeQueue(out[i], before->Fit);
                else
                {
                    if (work && !work->Take(kFitWork))
                        return {};
                    LiftBoarding::FitQueue(out[i], mine.Bottom, mine.Ahead, all(around), aprons);
                    if (work)
                    {
                        ++work->Of->Fits;
                        auto& kept = work->Of->Laid[world.Drawn[static_cast<i32>(i)]];
                        kept.FitKey = key;
                        kept.Fit = out[i];
                    }
                }
                LiftBoarding::KeepHouses(out[i], mine.Bottom, mine.Ahead, buildings);
            }
            // Where those wait who find no place in a queue: when all of them are laid.
            TArray<LiftBoarding::KeepOut> around;
            around.Append(keepOut.data(), static_cast<i32>(keepOut.size()));
            around.Append(aprons.data(), static_cast<i32>(aprons.size()));
            for (sizet i = 0; i < places.size(); ++i)
            {
                const Place& mine = places[i];
                LiftBoarding::AddKeepOuts(out[i], mine.Bottom, mine.Ahead, true, around);
                LiftBoarding::AddKeepOuts(mine.Of->Top, mine.Top, mine.Ahead, around);
                // Those who ride a tow are on the snow, and those who rest or meet stand round the stations.
                around.Add({ mine.Bottom, mine.Top, 0.5f * mine.Of->Gauge + 1.5f, false, false, true });
                for (const glm::vec2 node : { mine.Bottom, mine.Top })
                    around.Add({ node, node, LiftBoarding::kBesideMetres, false, false, false });
            }
            for (sizet i = 0; i < places.size(); ++i)
            {
                const u64 key = LiftBoarding::WaitKey(out[i], places[i].Bottom, places[i].Ahead, all(around));
                if (const auto* before = known(i); before && before->WaitKey == key)
                {
                    out[i].Nearby = before->Whole.Nearby;
                    out[i].Holds = before->Whole.Holds;
                }
                else
                {
                    if (work && !work->Take(kWaitWork))
                        return {};
                    LiftBoarding::WaitNearby(out[i], places[i].Bottom, places[i].Ahead, all(around));
                    if (work)
                    {
                        ++work->Of->Waits;
                        auto& kept = work->Of->Laid[world.Drawn[static_cast<i32>(i)]];
                        kept.WaitKey = key;
                        kept.Whole = out[i];
                    }
                }
                LiftBoarding::AddNearby(out[i], places[i].Bottom, places[i].Ahead, LiftBoarding::kMostInLine, around);
            }
            return out;
        }
    } // namespace

    SupportParts SupportPartsFor(const Lifts::Machine& machine)
    {
        const Parts& parts = PartsFor(machine);
        return SupportParts{
            .Tower = parts.Tower,
            .TowerAsset = parts.TowerAsset,
            .TowerNominalHeight = parts.Height,
            .Station = parts.Station,
            .StationAsset = parts.StationAsset,
            .StationRopeHeight = parts.StationRope,
            .Gauge = parts.Gauge,
        };
    }

    glm::mat4 SupportFrame(const LiftLine::Layout& layout, const LiftLine::Support& support)
    {
        const auto p = layout.PointAt(support.Distance);
        return glm::rotate(glm::translate(glm::mat4(1), glm::vec3(p.x, support.Ground, p.y)),
                           static_cast<f32>(layout.Heading()), kUp);
    }

    void FitTowerVertices(TArray<Vertex>& vertices, f32 nominal, f32 height)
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

    Ref<MeshSource> BuildFittedTowerMesh(const MeshSource& source, f32 nominal, f32 height)
    {
        TArray<Vertex> vertices(source.GetVertices());
        if (std::abs(nominal - height) >= 1e-4f)
            FitTowerVertices(vertices, nominal, height);
        return RigidMesh(std::move(vertices), source.GetIndices());
    }

    f32 GroundGrid::ColumnX(i32 column) const
    {
        return First.x + (Aside > 0.0f ? Aside : Step) * static_cast<f32>(column);
    }

    f32 GroundGrid::RowZ(i32 row) const
    {
        const i32 coarse = Coarse < 0 ? row : std::min(row, Coarse);
        return First.y + Step * (static_cast<f32>(coarse) + static_cast<f32>(row - coarse) / static_cast<f32>(kFine));
    }

    f32 GroundGrid::At(glm::vec2 local) const
    {
        if (Across < 2 || Down < 2)
            return 0.0f;
        glm::vec2 cell = (local - First) / glm::vec2(Aside > 0.0f ? Aside : Step, Step);
        if (Coarse >= 0 && cell.y > static_cast<f32>(Coarse))
            cell.y += static_cast<f32>(kFine - 1) * (cell.y - static_cast<f32>(Coarse));
        const i32 x = std::clamp(static_cast<i32>(std::floor(cell.x)), 0, Across - 2);
        const i32 z = std::clamp(static_cast<i32>(std::floor(cell.y)), 0, Down - 2);
        const glm::vec2 f = glm::clamp(cell - glm::vec2(static_cast<f32>(x), static_cast<f32>(z)), 0.0f, 1.0f);
        const f32* row = Heights.GetData() + z * Across + x;
        return glm::mix(glm::mix(row[0], row[1], f.x), glm::mix(row[Across], row[Across + 1], f.x), f.y);
    }

    Footing StandOn(const std::function<f32(f32)>& ground, std::optional<f32> rise)
    {
        constexpr i32 half = 3;
        constexpr f32 step = kHalfSki / static_cast<f32>(half);
        std::array<f32, 2 * half + 1> heights{};
        for (i32 i = -half; i <= half; ++i)
            heights[static_cast<sizet>(i + half)] = ground(static_cast<f32>(i) * step);
        const f32 boots = heights[static_cast<sizet>(half)];
        Footing out;
        out.Rise = rise.value_or((heights.back() - heights.front()) / (2.0f * kHalfSki));
        f32 lift = 0.0f;
        for (i32 i = -half; i <= half; ++i)
            lift = std::max(lift, heights[static_cast<sizet>(i + half)] - boots - out.Rise * static_cast<f32>(i) * step);
        // With all of it people who queue there stood 30 cm up, as on a plank; with kBootsOver at most
        // the tips were half a metre deep.
        out.Height = boots + std::min(lift, std::clamp(0.55f * lift, kBootsOver, kBootsMost));
        return out;
    }

    f32 RiseAcross(const std::function<f32(f32)>& ground)
    {
        // Half as many readings do: no ski's end shows here whether it is a centimetre off.
        constexpr f32 step = 0.5f;
        const f32 rise = ground(3.0f * step) + ground(2.0f * step) + ground(step) - ground(-step) - ground(-2.0f * step) - ground(-3.0f * step);
        return rise / (12.0f * step);
    }

    glm::vec2 GroundGrid::Within(glm::vec2 local) const
    {
        return glm::clamp(local, First, { ColumnX(std::max(Across, 1) - 1), RowZ(std::max(Down, 1) - 1) });
    }

    glm::vec2 GroundGrid::RiseAt(glm::vec2 local) const
    {
        // Past the grid's edge the snow goes on as it lies there.
        constexpr f32 reach = 1.0f;
        if (Across < 2 || Down < 2)
            return { 0.0f, 0.0f };
        const glm::vec2 last{ ColumnX(Across - 1), RowZ(Down - 1) };
        local = glm::max(glm::min(local, last - reach), First + reach);
        return { (At(local + glm::vec2(reach, 0.0f)) - At(local - glm::vec2(reach, 0.0f))) / (2.0f * reach),
                 (At(local + glm::vec2(0.0f, reach)) - At(local - glm::vec2(0.0f, reach))) / (2.0f * reach) };
    }

    glm::vec3 Station::NormalAt(const LiftBoarding::Stance& stance, f32 yaw) const
    {
        const f32 c = std::cos(yaw), s = std::sin(yaw);
        const glm::vec2 rise = Ground.RiseAt({ stance.At.x, stance.At.z }) * (1.0f - stance.Floor) + stance.Slope;
        return glm::normalize(glm::vec3(-(rise.x * c + rise.y * s), 1.0f, -(rise.y * c - rise.x * s)));
    }

    glm::vec3 Station::PointAt(const LiftBoarding::Stance& stance, f32 yaw) const
    {
        const f32 c = std::cos(yaw), s = std::sin(yaw);
        const auto& at = stance.At;
        const f32 snow = Ground.Heights.IsEmpty() ? Origin.y : Ground.At({ at.x, at.z });
        return { Origin.x + at.x * c + at.z * s, glm::mix(snow, Origin.y, stance.Floor) + at.y, Origin.z - at.x * s + at.z * c };
    }

    void Present(Scene& scene, World& world, f64 displayed, bool loadModels)
    {
        world.Riders.clear();
        world.Boarded.clear();
        world.Records.clear();
        world.Attendants.Reset();
        world.Eye = CameraPosition(scene);
        const auto* site = Construction::Find(scene);
        const auto* lifts = Lifts::Find(scene);
        const auto content = Content::ForScene(scene);
        const auto now = static_cast<f64>(Clock::Now(scene));
        // Lift geometry is in absolute coordinates.
        auto wind = scene.GetWindField();
        wind.Origin = scene.RebasedToAbsolute(glm::vec3(0.0f));
        std::erase_if(world.Seats, [&](const auto& entry)
                      { return entry.second.Delivery + static_cast<f64>(kSeatKnownSeconds) < displayed; });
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
        world.Drawn.Reset();
        u64 queueKey = world.KeepOutKey;
        if (site && content)
        {
            // Every lift's stations first: a queue keeps off those beside it.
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
                    line.Drive = line.Machine = *machine;
                    line.Gauge = PartsFor(*machine).Gauge;
                    line.Tow = !machine->Aerial && machine->CarrierCapacity == 1;
                    line.SwingLimit = static_cast<f32>(geometry->SwingRadians);
                    line.Cables = line.SwingLimit > 0.0f ? line.Layout.Supports.Num() : 1;
                    line.Fingerprint = key;
                    line.Lift = lift ? lift->Id : 0;
                    if (!BuildPath(scene, line, *geometry))
                        continue;
                    PlanStations(line);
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
                world.Drawn.Add(record.Id);
                CanonicalHasher hash;
                hash.WriteU64(queueKey);
                hash.WriteU64(record.Id);
                hash.WriteU64(key);
                queueKey = hash.Finish();
            }
            const u64 wanted = queueKey == 0 ? 1 : queueKey;
            // A road, a piste, a house or a lift has come or gone since: the queues move out of its way.
            if (std::ranges::any_of(world.Drawn, [&](u64 id)
                                    { return world.Lines.at(id).QueueKey != wanted; }))
                LayQueues(world, wanted);
            else
            {
                world.QueueKey = world.QueueWanted = wanted;
                world.Laying = false;
            }
            for (const auto& record : site->Records)
            {
                if (std::ranges::find(world.Drawn, record.Id) == world.Drawn.end())
                    continue;
                const auto it = operated.find(record.Id);
                const auto* lift = it == operated.end() ? nullptr : it->second;
                auto& line = world.Lines.at(record.Id);
                // Render resources can disappear in Play. Only a new layout
                // or a rewind invalidates the sampled drive and its riders.
                const bool changeModels = loadModels != (line.Symbol != 0);
                if (changeModels || !OwnersIntact(scene, line))
                {
                    repack |= changeModels;
                    Clear(scene, line.Owners);
                    line.Owners.Reset();
                    line.Symbol = 0;
                    CreateOwners(scene, line, loadModels);
                }
                present.insert(record.Id);
                line.Status = lift ? Lifts::StatusOf(scene, *lift) : Lifts::Status{ Lifts::LiftState::Stopped, Lifts::StopCause::NotInNetwork };
                // Slower in the wind, or stopping (#1864), from the tick that has begun on.
                const auto ahead = lift ? Lifts::InWindFrom(scene, *lift, line.Status, static_cast<u64>(now)) : std::nullopt;
                if (ahead)
                    lift = &*ahead;
                // People meet a slow carrier elsewhere than a fast one.
                if (const u32 speed = lift ? lift->SpeedPercent : 100; speed != line.SpeedPercent)
                {
                    line.SpeedPercent = speed;
                    line.Machine = Lifts::AtSpeed(line.Drive, speed);
                    // The ground they have is the same.
                    const LiftBoarding::Valley before = std::move(line.Bottom);
                    const u64 queued = line.QueueKey;
                    PlanStations(line);
                    if (queued != 0)
                        LiftBoarding::TakeQueue(line.Bottom, before);
                    line.QueueKey = queued;
                    line.GroundRevision = ~0ull;
                    // Whoever is on it arrives at another second now: what was known by the old one is over.
                    line.Delayed.clear();
                    std::erase_if(world.Seats, [&](const auto& seat)
                                  { return seat.second.Lift == line.Lift && seat.second.Delivery > now; });
                }
                line.WaitSeconds = lift ? Lifts::QueueWaitSeconds(scene, *lift, line.Status) : 0;
                Advance(line, lift, now, displayed, static_cast<f64>(record.TestReadyAt) - site->TestDurationSeconds, wind);
                // As far behind the valley station as the queue reaches, in steps that double.
                std::span<const LiftBoarding::Joiner> joining;
                if (lift && world.Joining)
                {
                    if (const auto found = world.Joining->find(lift->Id); found != world.Joining->end())
                        joining = { found->second.GetData(), static_cast<sizet>(found->second.Num()) };
                }
                const u32 coming = (lift ? lift->QueueLength() : 0) + static_cast<u32>(joining.size());
                f32 behind = std::max(line.GroundBehind, 128.0f);
                const bool nearby = coming > line.Bottom.Holds && !line.Bottom.Nearby.IsEmpty();
                const f32 back = LiftBoarding::QueueDistance(line.Bottom, static_cast<f32>(coming));
                while (behind < (nearby ? std::min(back, line.Bottom.Queue.Length()) : back) + 10.0f)
                    behind *= 2.0f;
                // And those who stand by until there is room in it.
                const u32 loose = nearby ? std::min(std::bit_ceil(coming - line.Bottom.Holds), static_cast<u32>(line.Bottom.Nearby.Num())) : 0;
                if (line.GroundRevision != site->Revision || behind > line.GroundBehind || loose > line.GroundNearby)
                {
                    line.GroundNearby = loose;
                    for (const glm::vec3& place : std::span(line.Bottom.Nearby.GetData(), loose))
                    {
                        while (behind < 10.0f - place.y)
                            behind *= 2.0f;
                    }
                    ReadStationGround(scene, *site, line, behind);
                    line.GroundRevision = site->Revision;
                    line.GroundBehind = behind;
                }
                line.Near = !world.Eye || std::ranges::any_of(line.Stations, [&](const Station& station)
                                                              { return glm::distance(station.Origin, *world.Eye) < kNearMetres; });
                if (!line.Near)
                {
                    // Or beside a long queue, however far that is from its head.
                    const auto place = [&](f32 ahead)
                    { return line.Stations[0].PointAt(LiftBoarding::QueuePlace(line.Bottom, 0, ahead, glm::vec2(0.5f)), line.Yaw); };
                    const glm::vec3 head = place(0.0f);
                    const glm::vec3 row = place(static_cast<f32>(coming)) - head;
                    const f32 along = glm::dot(row, row) > 1.0f ? std::clamp(glm::dot(*world.Eye - head, row) / glm::dot(row, row), 0.0f, 1.0f) : 0.0f;
                    line.Near = glm::distance(head + along * row, *world.Eye) < kNearMetres + kNearSlack;
                }
                line.DrawnDown.Init(0.0f, line.Grips.Num());
                line.HandAt.Init(0.0f, line.Grips.Num());
                line.Loaded.Init(0.0f, line.Grips.Num());
                line.LastBoarded = 1.0e9;
                line.LastGrip = -1;
                line.Handed = {};
                line.Leaving.Reset();
                line.Foreseen = false;
                if (lift)
                {
                    world.Records.emplace(lift->Id, record.Id);
                    line.Boarded = lift->BoardedToday;
                    if (line.Near && line.Status.State != Lifts::LiftState::TestRun)
                    {
                        line.Leaving = LiftBoarding::Forecast(*lift, line.Machine, line.Bottom, lifts->LoadingDisruption, static_cast<u64>(now),
                                                              line.RiderTime, world.ForecastSeconds, joining);
                        line.Foreseen = true;
                    }
                    // Surface riders share one terrain overlay. A chair needs no ground.
                    u32 boarded = 0;
                    const auto board = [&](const Construction::GroundHeightQuery& ground)
                    { boarded = Board(world, line, *lift, joining, now, lifts->LoadingDisruption, ground); };
                    if (line.Machine.Aerial || (lift->QueueLength() == 0 && lift->OnLine() == 0 && joining.empty()) ||
                        !Construction::WithDrawnHeights(scene, *site, board).Accepted)
                        board({});
                    world.Boarded.emplace(lift->Id, boarded);
                    ShowAttendant(world, line, *lift);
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
        for (auto& entry : world.Lines)
            Publish(scene, entry.second);
        PlaceSymbols(scene, world);
    }

    TArray<TArray<InstanceData>> CablePieces(const Line& line)
    {
        TArray<TArray<InstanceData>> pieces;
        pieces.SetNum(line.Cables);
        for (const auto& chord : line.Rope.Strands(CableThickness(line), glm::vec4(1)))
            pieces[line.Cables > 1 ? SpanAt(line, glm::dvec3(chord.Transform[3])) : 0].Add(chord);
        return pieces;
    }

    Attention AttentionOf(const Line& line)
    {
        switch (line.Status.State)
        {
            case Lifts::LiftState::Running:
            case Lifts::LiftState::Closing:
                if (line.Status.Cause == Lifts::StopCause::Wind)
                    return Attention::Wind; // its last riders go up, and nobody follows them
                return line.WaitSeconds > Guests::Tuning::kToleratedWaitSeconds ? Attention::Queue : Attention::None;
            case Lifts::LiftState::TestRun:
                return Attention::None; // the player is testing it, and its panel counts the test down
            case Lifts::LiftState::Stopped:
                break;
        }
        switch (line.Status.Cause)
        {
            // Out of its hours or its season a lift stands still as it should.
            case Lifts::StopCause::None:
            case Lifts::StopCause::AfterHours:
            case Lifts::StopCause::OutOfSeason:
            case Lifts::StopCause::TestRun:
                return Attention::None;
            case Lifts::StopCause::UnderConstruction:
            case Lifts::StopCause::TemporaryClosure:
                return Attention::Closed;
            case Lifts::StopCause::Wind:
                return Attention::Wind;
            case Lifts::StopCause::NotInNetwork:
            case Lifts::StopCause::NotBuilt:
            case Lifts::StopCause::NoOperators:
            case Lifts::StopCause::UnknownType:
            case Lifts::StopCause::LineRebound:
            case Lifts::StopCause::Count:
                break;
        }
        return Attention::Fault;
    }

    u64 SymbolAt(const World& world, const glm::vec2 pixel)
    {
        for (const auto& slot : world.PlacedSymbols)
        {
            if (pixel.x >= slot.Min.x && pixel.y >= slot.Min.y && pixel.x < slot.Max.x && pixel.y < slot.Max.y)
                return slot.Record;
        }
        return 0;
    }

    void Register(GameModuleRegistry& registry)
    {
        for (const auto& part : kParts)
        {
            registry.AddPackagedContent(std::string(part.Tower));
            if (!part.Carrier.empty())
                registry.AddPackagedContent(std::string(part.Carrier));
            for (const auto station : part.Station)
                registry.AddPackagedContent(std::string(station));
        }
    }
} // namespace Kestrel::LiftVisuals
