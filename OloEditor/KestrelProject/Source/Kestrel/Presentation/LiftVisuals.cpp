#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LiftVisuals.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/SlugData.h"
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
        constexpr glm::vec4 kSpokeMark(0.38f, 0.44f, 0.44f, 1);
        constexpr glm::vec4 kTimber(0.45f, 0.22f, 0.09f, 1);
        constexpr glm::vec4 kTowHandle(0.86f, 0.58f, 0.20f, 1);
        constexpr f32 kReturnRise = 1.25f;
        constexpr f32 kDeckHalfLength = LiftBoarding::kBoxDeckHalf;
        constexpr f32 kChairForward = -0.42f;
        constexpr f32 kSeatDrop = 2.40f;
        constexpr f64 kDeckGap = 0.08;
        constexpr f32 kLabelFontSize = 15.0f;
        constexpr f32 kLabelPanelAlpha = 0.84f;
        constexpr glm::vec3 kLabelPanel{ 0.07f, 0.09f, 0.13f };
        // A queue past the wait guests accept; the sign's "!" says the same without colour.
        constexpr glm::vec3 kLabelAlert{ 0.42f, 0.04f, 0.06f };
        constexpr f32 kLabelCollisionGapPx = 6.0f;
        constexpr i32 kStationRimSegments = 32;
        constexpr f32 kRimOffset = 0.08f;
        constexpr f32 kMastClearanceAboveWheel = 0.85f;
        constexpr f32 kSemaphoreArmLength = 0.90f;

        // Registry handles and the #1930 attachment table in Assets/Models/Lifts.
        struct Parts
        {
            std::string_view Tower;
            u64 TowerAsset;
            std::string_view Carrier;
            u64 CarrierAsset;
            f32 Height;
            f32 Gauge;
            // The two stations (#2147): the height they carry the rope going up at, and
            // how far the roof or girder over the wheel reaches above it.
            std::array<std::string_view, 2> Station;
            std::array<u64, 2> StationAsset;
            f32 StationRope;
            f32 StationCrown;
        };

        constexpr std::array<Parts, 4> kParts{ {
            { "Models/Lifts/RopeTow/RopeTowPost.gltf", 3329121325424926832ull, {}, 0, 1.12f, 1.8f, { "Models/Lifts/RopeTow/RopeTowDrive.gltf", "Models/Lifts/RopeTow/RopeTowReturn.gltf" }, { 8445046446818867936ull, 9183208958141294921ull }, 1.0f, 0.0f },
            { "Models/Lifts/TBar/TBarTower.gltf", 7873262816215073066ull, "Models/Lifts/TBar/TBarCarrier.gltf", 13465312571516695807ull, 7.41f, 3.0f, { "Models/Lifts/TBar/TBarValleyStation.gltf", "Models/Lifts/TBar/TBarTopStation.gltf" }, { 16917885661237776948ull, 14261979164709242931ull }, 5.0f, 1.3f },
            { "Models/Lifts/SingleChair/SingleChairTower.gltf", 2289705150573591279ull, "Models/Lifts/SingleChair/SingleChairCarrier.gltf", 4762551842555874171ull, 8.91f, 2.4f, { "Models/Lifts/SingleChair/SingleChairValleyStation.gltf", "Models/Lifts/SingleChair/SingleChairTopStation.gltf" }, { 12992788231816620589ull, 3032288956794060256ull }, 3.2f, 0.0f },
            { "Models/Lifts/DoubleChair/DoubleChairTower.gltf", 11941075941283540225ull, "Models/Lifts/DoubleChair/DoubleChairCarrier.gltf", 16709541330268048486ull, 10.91f, 4.2f, { "Models/Lifts/DoubleChair/DoubleChairValleyStation.gltf", "Models/Lifts/DoubleChair/DoubleChairTopStation.gltf" }, { 1226755941000828329ull, 10570583523669378270ull }, 3.6f, 2.8f },
        } };
        // A station stands where its wheel is on the rope. The lift type sets the rope's
        // height, so a type that asks for another one keeps the station built from boxes.
        constexpr f32 kStationRopeAgrees = 0.05f;
        // What turns with the wheel: this far beyond the rope and to either side of its plane.
        constexpr f32 kWheelRim = 0.05f;
        constexpr f32 kWheelHalfDepth = 0.21f;
        // The camera sees how people move at a station from here.
        constexpr f32 kNearMetres = 400.0f;
        // A T-bar let go of is wound in again within this distance.
        constexpr f32 kBarUpMetres = 1.5f;
        // How far ahead of its own time a queue's departures are worked out.
        constexpr f64 kForecastSeconds = 5.0;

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
                // A bar coming back must clear the snow on its own side.
                const auto* site = Construction::Find(scene);
                const i32 n = static_cast<i32>(std::ceil(layout.Horizontal / LiftLine::kProfileStep));
                for (i32 j = 0; j <= n; ++j)
                {
                    const f64 fraction = static_cast<f64>(j) / n;
                    const auto point = layout.PointAt(layout.Horizontal * fraction);
                    const auto dir = layout.Direction();
                    const auto across = glm::dvec2(dir.y, -dir.x) * (0.5 * line.Gauge);
                    const auto read = [&](glm::dvec2 at)
                    {
                        const auto ground = Construction::ReadGroundHeight(scene, *site, glm::vec2(at));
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

        glm::mat4 SupportFrame(const Line& line, const LiftLine::Support& support)
        {
            const auto p = line.Layout.PointAt(support.Distance);
            return glm::rotate(glm::translate(glm::mat4(1), glm::vec3(p.x, support.Ground, p.y)),
                               static_cast<f32>(line.Layout.Heading()), kUp);
        }

        f32 WheelHalfRise(const Line& line)
        {
            return line.Tow ? 0.5f * kReturnRise : 0.0f;
        }

        f32 WheelRadius(const Line& line)
        {
            return std::hypot(line.Gauge * 0.5f, WheelHalfRise(line));
        }

        // The bullwheel in its station's frame:
        // origin at hub, +X toward outgoing strand, +Y along wheel axle, +Z uphill.
        glm::mat4 WheelInStation(const Line& line, f32 height)
        {
            const f32 halfGauge = line.Gauge * 0.5f;
            const f32 halfRise = WheelHalfRise(line);
            glm::mat4 frame = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, height + halfRise, 0.0f));
            if (halfRise > 0.0f)
                frame = glm::rotate(frame, -std::atan2(halfRise, halfGauge), glm::vec3(0.0f, 0.0f, 1.0f));
            return frame;
        }

        const LiftLine::Support& SupportAt(const Line& line, i32 end)
        {
            return end == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
        }

        // Of station `end` (0 = bottom, 1 = top), in the world.
        glm::mat4 WheelFrame(const Line& line, i32 end)
        {
            const auto& support = SupportAt(line, end);
            return SupportFrame(line, support) * WheelInStation(line, static_cast<f32>(support.Height));
        }

        // How far the station reaches above the higher rope: what the signal must clear.
        f32 CrownRise(const Line& line, i32 end)
        {
            return line.Stations[end].Modelled ? PartsFor(line.Machine).StationCrown : 0.0f;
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

        // A part built from one trim sheet (#2147) keeps its material. A part
        // with several cannot: one of them would dress the whole mesh.
        Look RigidPart(u64 asset, bool loadModels, f32 nominal = 0, f32 height = 0)
        {
            const auto model = Part(asset, loadModels);
            if (!model)
                return {};
            TArray<Vertex> vertices(model->GetVertices());
            if (std::abs(nominal - height) >= 1e-4f)
                FitTower(vertices, nominal, height);
            Look look;
            look.Mesh = RigidMesh(std::move(vertices), model->GetIndices());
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
                OLO_CORE_ERROR("[Kestrel] Lift part {} has nothing between {} and {} m", asset, low, high);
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
                OLO_CORE_ERROR("[Kestrel] Lift station {} has no wheel where the rope runs; it is drawn without one that turns", asset);
            return pieces;
        }

        // Compact 1950s rope-tow handle (rope clamp + short hanging strap + crossbar grip)
        // baked into one rigid mesh so empty tow carriers read clearly at every zoom without
        // adding extra draw calls or instances. Pivot (0,0,0) sits on the rope centerline.
        Ref<MeshSource> BuildTowHandleMesh(const MeshSource& cube)
        {
            struct PartBox
            {
                glm::vec3 Center;
                glm::vec3 Size;
            };
            constexpr std::array<PartBox, 3> kBoxes{ {
                { { 0.0f, 0.0f, 0.0f }, { 0.16f, 0.16f, 0.28f } },
                { { 0.0f, -0.19f, 0.0f }, { 0.06f, 0.30f, 0.06f } },
                { { 0.0f, -0.35f, 0.0f }, { 0.46f, 0.09f, 0.09f } },
            } };
            TArray<Vertex> vertices;
            TArray<u32> indices;
            vertices.Reserve(static_cast<i32>(kBoxes.size()) * cube.GetVertices().Num());
            indices.Reserve(static_cast<i32>(kBoxes.size()) * cube.GetIndices().Num());
            for (const auto& part : kBoxes)
            {
                const auto base = static_cast<u32>(vertices.Num());
                const glm::mat4 xform = glm::scale(glm::translate(glm::mat4(1.0f), part.Center), part.Size);
                const glm::mat3 normalMat = glm::transpose(glm::inverse(glm::mat3(xform)));
                for (const auto& src : cube.GetVertices())
                {
                    Vertex v = src;
                    v.Position = glm::vec3(xform * glm::vec4(src.Position, 1.0f));
                    if (glm::length(src.Normal) > 1e-6f)
                        v.Normal = glm::normalize(normalMat * src.Normal);
                    vertices.Add(v);
                }
                for (const u32 idx : cube.GetIndices())
                    indices.Add(base + idx);
            }
            return RigidMesh(std::move(vertices), std::move(indices));
        }

        glm::vec2 LabelSize(const Ref<Font>& fontAsset, f32 fontPx, f32 kerning, std::string_view labelText)
        {
            f32 widthPx = static_cast<f32>(labelText.size()) * fontPx * 0.56f;
            if (Ref<Font> font = fontAsset ? fontAsset : Font::GetDefault())
            {
                if (const auto* slug = font->GetSlugData())
                {
                    const f64 span = static_cast<f64>(slug->Metrics.AscenderY) - static_cast<f64>(slug->Metrics.DescenderY);
                    if (std::isfinite(span) && std::abs(span) > 1e-12)
                        widthPx = font->MeasureLine(labelText, static_cast<f32>(1.0 / span), kerning) * fontPx;
                }
            }
            return { std::max(72.0f, std::ceil(widthPx) + 18.0f), std::max(24.0f, std::ceil(fontPx * 1.55f) + 6.0f) };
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

        void SetLabelVisible(Entity entity, std::string_view labelText, bool visible)
        {
            auto& anchor = entity.GetComponent<UIWorldAnchorComponent>();
            auto& panel = entity.GetComponent<UIPanelComponent>();
            auto& text = entity.GetComponent<UITextComponent>();
            if (visible)
            {
                anchor.m_TargetEntity = entity.GetUUID();
                panel.m_BackgroundColor.a = kLabelPanelAlpha;
                text.m_Color.a = 1.0f;
                if (text.m_Text != labelText)
                    text.m_Text.assign(labelText);
            }
            else
            {
                anchor.m_TargetEntity = UUID(0);
                panel.m_BackgroundColor.a = 0.0f;
                text.m_Color.a = 0.0f;
                text.m_Text.clear();
            }
        }

        bool WaitsTooLong(const Line& line)
        {
            return line.WaitSeconds > Guests::Tuning::kToleratedWaitSeconds;
        }

        // Where stations align in view, a queue that costs guests' patience keeps its sign,
        // then the closer station does.
        void ResolveLabelCollisions(Scene& scene, World& world)
        {
            bool anyLabels = false;
            for (const auto& [recordId, line] : world.Lines)
            {
                if (line.Labels[0] || line.Labels[1])
                {
                    anyLabels = true;
                    break;
                }
            }
            if (!anyLabels)
                return;

            glm::mat4 cameraVP(1.0f);
            if (!ResolveCameraViewProjection(scene, cameraVP))
            {
                for (const auto& [recordId, line] : world.Lines)
                {
                    for (i32 end = 0; end < 2; ++end)
                    {
                        if (!line.Labels[end])
                            continue;
                        auto entity = *scene.TryGetEntityWithUUID(UUID(line.Labels[end]));
                        SetLabelVisible(entity, line.LabelText[end], true);
                    }
                }
                return;
            }

            const f32 vpW = static_cast<f32>(scene.GetViewportWidth());
            const f32 vpH = static_cast<f32>(scene.GetViewportHeight());
            world.LabelCandidates.Reset();
            world.PlacedLabelRects.Reset();

            for (const auto& [recordId, line] : world.Lines)
            {
                for (i32 end = 0; end < 2; ++end)
                {
                    if (!line.Labels[end])
                        continue;
                    auto entity = *scene.TryGetEntityWithUUID(UUID(line.Labels[end]));
                    const auto& anchor = entity.GetComponent<UIWorldAnchorComponent>();
                    const auto& rect = entity.GetComponent<UIRectTransformComponent>();
                    const glm::vec3 worldPos = scene.ComputeWorldPosition(entity) + anchor.m_WorldOffset;
                    const glm::vec4 clipPos = cameraVP * glm::vec4(worldPos, 1.0f);
                    if (!std::isfinite(clipPos.x) || !std::isfinite(clipPos.y) || !std::isfinite(clipPos.z) ||
                        !std::isfinite(clipPos.w) || clipPos.w <= 0.0f)
                    {
                        SetLabelVisible(entity, line.LabelText[end], false);
                        continue;
                    }
                    const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
                    if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) || !std::isfinite(ndc.z) ||
                        ndc.z < -1.0f || ndc.z > 1.0f)
                    {
                        SetLabelVisible(entity, line.LabelText[end], false);
                        continue;
                    }
                    const f32 screenX = (ndc.x * 0.5f + 0.5f) * vpW;
                    const f32 screenY = (1.0f - (ndc.y * 0.5f + 0.5f)) * vpH;
                    const glm::vec2 minPt{ screenX - rect.m_SizeDelta.x * 0.5f, screenY - rect.m_SizeDelta.y };
                    const glm::vec2 maxPt = minPt + rect.m_SizeDelta;
                    if (maxPt.x < 0.0f || minPt.x > vpW || maxPt.y < 0.0f || minPt.y > vpH)
                    {
                        SetLabelVisible(entity, line.LabelText[end], false);
                        continue;
                    }
                    world.LabelCandidates.Add(World::LabelSlot{ recordId, end, line.Labels[end], clipPos.w, ndc.z, minPt, maxPt });
                }
            }

            std::ranges::sort(world.LabelCandidates, [&](const World::LabelSlot& a, const World::LabelSlot& b)
                              {
                const bool alertA = a.End == 0 && WaitsTooLong(world.Lines.at(a.Record));
                const bool alertB = b.End == 0 && WaitsTooLong(world.Lines.at(b.Record));
                if (alertA != alertB)
                    return alertA;
                if (a.DepthW < b.DepthW)
                    return true;
                if (b.DepthW < a.DepthW)
                    return false;
                if (a.DepthZ < b.DepthZ)
                    return true;
                if (b.DepthZ < a.DepthZ)
                    return false;
                if (a.End != b.End)
                    return a.End < b.End;
                return a.Record < b.Record; });

            for (const auto& slot : world.LabelCandidates)
            {
                const auto& line = world.Lines.at(slot.Record);
                auto entity = *scene.TryGetEntityWithUUID(UUID(slot.Entity));
                const bool overlaps = std::ranges::any_of(world.PlacedLabelRects, [&](const glm::vec4& placed)
                                                          { return slot.Min.x < placed.z + kLabelCollisionGapPx &&
                                                                   slot.Max.x + kLabelCollisionGapPx > placed.x &&
                                                                   slot.Min.y < placed.w + kLabelCollisionGapPx &&
                                                                   slot.Max.y + kLabelCollisionGapPx > placed.y; });
                if (overlaps)
                {
                    SetLabelVisible(entity, line.LabelText[slot.End], false);
                }
                else
                {
                    world.PlacedLabelRects.Add({ slot.Min.x, slot.Min.y, slot.Max.x, slot.Max.y });
                    SetLabelVisible(entity, line.LabelText[slot.End], true);
                }
            }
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

        // A compact drive frame, boarding deck and planar spoked bullwheel.
        // Every bullwheel rim segment lives in WheelFrame so tilted rope-tow wheels
        // stay planar and concentric with the circular rope wrap.
        void AddStation(Line& line, TArray<InstanceData>& parts, i32 end)
        {
            const auto& support = SupportAt(line, end);
            const auto base = SupportFrame(line, support);
            const auto wheel = WheelFrame(line, end);
            const f32 height = static_cast<f32>(support.Height);
            const f32 halfGauge = line.Gauge * 0.5f;
            const f32 halfRise = WheelHalfRise(line);
            const f32 hubY = height + halfRise;
            const f32 crown = CrownRise(line, end);
            const f32 wheelRadius = WheelRadius(line);
            const f32 maxWheelY = height + (line.Tow ? kReturnRise : 0.0f);
            const auto box = [&](const glm::mat4& frame, glm::vec3 point, glm::vec3 size, glm::vec4 color, f32 yaw = 0.0f)
            {
                const auto model = glm::scale(glm::rotate(glm::translate(frame, point), yaw, kUp), size);
                parts.Add(MakeRopeInstance(static_cast<u64>(parts.Num() + 1), model, color));
            };
            // A model brings everything but the signal, which rises from the wheel's axle through its roof.
            if (line.Stations[end].Modelled)
            {
                const f32 foot = hubY + 0.08f;
                const f32 head = maxWheelY + crown + kMastClearanceAboveWheel;
                box(base, { 0.0f, 0.5f * (foot + head), 0.0f }, { 0.10f, head - foot, 0.10f }, kSteel);
                return;
            }
            // A plank whose top runs from one point to another, along the line.
            const auto slab = [&](glm::vec3 from, glm::vec3 to, f32 width)
            {
                const glm::vec3 run = to - from;
                auto model = glm::translate(base, 0.5f * (from + to));
                model = glm::rotate(model, -std::atan2(run.y, run.z), glm::vec3(1, 0, 0));
                model = glm::translate(model, glm::vec3(0.0f, -0.09f, 0.0f));
                model = glm::scale(model, glm::vec3(width, 0.18f, glm::length(run)));
                parts.Add(MakeRopeInstance(static_cast<u64>(parts.Num() + 1), model, kTimber));
            };
            // Sunk footing + central timber column stopping below the wheel hub.
            box(base, { 0.0f, -0.10f, 0.0f }, { 1.05f, 0.90f, 1.05f }, kSteel);
            const f32 postTop = std::max(0.45f, hubY - (line.Tow ? 0.22f : 0.18f));
            box(base, { 0.0f, postTop * 0.5f, 0.0f }, { 0.44f, postTop, 0.44f }, kTimber);
            if (line.Machine.Aerial)
            {
                const f32 deck = end == 0 ? DeckHeight(line, support, false) : line.UnloadDeck;
                box(base, { halfGauge, deck - 0.1f, 0.0f }, { 1.8f, 0.2f, 2.0f * kDeckHalfLength }, kTimber);
                // Legs terminate flush with the deck underside (deck - 0.20) so they never poke through.
                const f32 legTop = deck - 0.20f;
                const f32 legBottom = -0.50f;
                const f32 legHeight = std::max(0.2f, legTop - legBottom);
                for (f32 z : { -0.85f, 0.85f })
                    box(base, { halfGauge, legBottom + legHeight * 0.5f, z }, { 0.22f, legHeight, 0.22f }, kSteel);
                // People go up beside the chairs' turn and come down past the deck. Both
                // ramps go on into the ground, wherever it is.
                using namespace LiftBoarding;
                if (end == 0)
                {
                    const f32 x = halfGauge + kBoxAside;
                    const f32 below = deck + 1.0f;
                    slab({ x + 0.35f, deck, -kDeckHalfLength + 0.01f }, { x + 0.35f, deck, kDeckHalfLength - 0.01f }, 0.9f);
                    slab({ x, deck - below, -kDeckHalfLength - below * kBoxRampRun }, { x, deck, -kDeckHalfLength }, 1.3f);
                }
                else
                {
                    const f32 landing = kBoxGlide + kChairForward;
                    const f32 fall = deck / (landing - kDeckHalfLength);
                    const f32 middle = 0.5f * (kDeckHalfLength + landing);
                    const f32 beyond = landing + 1.0f / std::max(fall, 0.1f);
                    slab({ halfGauge, deck, kDeckHalfLength }, { halfGauge, 0.5f * deck, middle }, 1.8f);
                    slab({ halfGauge, 0.5f * deck, middle }, { halfGauge, deck - fall * (beyond - kDeckHalfLength), beyond }, 1.8f);
                }
            }
            // Bearing housing aligned with the wheel axle, bridging the timber column into the hub.
            box(wheel, { 0.0f, -0.04f, 0.0f }, { 0.48f, 0.34f, 0.48f }, kSteel);
            // Vertical signal mast rising cleanly from above the hub cap to above the bullwheel envelope.
            const f32 mastBottom = hubY + 0.08f;
            const f32 mastTop = maxWheelY + kMastClearanceAboveWheel;
            box(base, { 0.0f, 0.5f * (mastBottom + mastTop), 0.0f }, { 0.12f, mastTop - mastBottom, 0.12f }, kSteel);
            // Planar 32-segment bullwheel rim concentric with the rope wrap.
            constexpr f32 kTwoPi = 2.0f * std::numbers::pi_v<f32>;
            const f32 rimRadius = wheelRadius - kRimOffset;
            const f32 chord = 2.0f * rimRadius * std::sin(std::numbers::pi_v<f32> / static_cast<f32>(kStationRimSegments)) * 1.08f;
            for (i32 i = 0; i < kStationRimSegments; ++i)
            {
                const f32 angle = kTwoPi * static_cast<f32>(i) / static_cast<f32>(kStationRimSegments);
                box(wheel, { rimRadius * std::cos(angle), 0.0f, -rimRadius * std::sin(angle) },
                    { 0.12f, 0.15f, chord }, kSteel, angle);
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
            auto& strand = Batch(scene, line.Owners, "Lift rope", { mesh, {} });
            strand.Instances.Add(MakeStrandInstance(scene.AbsoluteToRebased(anchor), thickness, kCable));
            if (loadModels)
            {
                const f32 rise = line.Tow ? kReturnRise : 0.0f;
                for (i32 i = 0; i < 2; ++i)
                {
                    auto label = Owner(scene, line.Owners, "Lift station");
                    line.Labels[i] = line.Owners.Last();
                    const auto& s = i == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
                    auto& transform = label.GetComponent<TransformComponent>();
                    transform.Translation = scene.AbsoluteToRebased(glm::vec3(SupportFrame(line, s)[3]));
                    auto& canvas = label.AddComponent<UICanvasComponent>();
                    canvas.m_RenderMode = UICanvasRenderMode::ScreenSpaceOverlay;
                    canvas.m_ScaleMode = UICanvasScaleMode::ConstantPixelSize;
                    canvas.m_SortOrder = -10;
                    auto& rect = label.AddComponent<UIRectTransformComponent>();
                    rect.m_AnchorMin = { 0.0f, 0.0f };
                    rect.m_AnchorMax = { 0.0f, 0.0f };
                    rect.m_Pivot = { 0.5f, 1.0f };
                    rect.m_SizeDelta = { 180.0f, 26.0f };
                    auto& worldAnchor = label.AddComponent<UIWorldAnchorComponent>();
                    worldAnchor.m_TargetEntity = label.GetUUID();
                    worldAnchor.m_WorldOffset = kUp * (static_cast<f32>(s.Height) + rise + CrownRise(line, i) + kMastClearanceAboveWheel + 1.15f);
                    auto& panel = label.AddComponent<UIPanelComponent>();
                    panel.m_BackgroundColor = glm::vec4(kLabelPanel, kLabelPanelAlpha);
                    auto& text = label.AddComponent<UITextComponent>();
                    text.m_FontSize = kLabelFontSize;
                    text.m_Color = { 0.96f, 0.97f, 0.99f, 1.0f };
                    text.m_Alignment = UITextAlignment::MiddleCenter;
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
                if (!label || !label->HasComponent<TransformComponent>() || !label->HasComponent<UICanvasComponent>() ||
                    !label->HasComponent<UIRectTransformComponent>() || !label->HasComponent<UIWorldAnchorComponent>() ||
                    !label->HasComponent<UIPanelComponent>() || !label->HasComponent<UITextComponent>())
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
            std::map<u64, StationPieces> models;
            for (auto& [record, line] : world.Lines)
            {
                const auto& parts = PartsFor(line.Machine);
                for (i32 end = 0; end < 2; ++end)
                {
                    auto& station = line.Stations[end];
                    station.Wheel.Reset();
                    if (!station.Modelled)
                        continue;
                    const u64 asset = parts.StationAsset[end];
                    const auto [found, fresh] = models.try_emplace(asset);
                    if (fresh)
                        found->second = CutStation(asset, loadModels, WheelInStation(line, parts.StationRope), WheelRadius(line));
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
                    auto frame = SupportFrame(line, support);
                    frame[3] -= origin;
                    towers.Instances.Add(MakeRopeInstance(static_cast<u64>(towers.Instances.Num() + 1), frame, glm::vec4(1)));
                }
                const bool bar = !line.Tow && !line.Machine.Aerial;
                auto& moving = batches[{ parts.CarrierAsset, 0.0f }];
                auto& carriers = group(moving, line.Grips.Num(), line.Tow ? "Rope bindings" : "Lift carriers",
                                       [&]()
                                       {
                                           if (line.Tow)
                                               return Look{ cube ? BuildTowHandleMesh(*cube) : Ref<MeshSource>{}, {} };
                                           return bar ? RigidPiece(parts.CarrierAsset, loadModels, -kDrumEnd, 1.0f) : RigidPart(parts.CarrierAsset, loadModels); });
                line.Moving = moving;
                line.FirstCarrier = carriers.Instances.Num();
                carriers.Instances.SetNum(line.FirstCarrier + line.Grips.Num());
                line.Drawn = {};
                for (i32 piece = 0; bar && piece < 2; ++piece)
                {
                    // Every T-bar line adds as many to each of the three, so the slots agree.
                    auto& id = batches[{ parts.CarrierAsset, static_cast<f32>(piece + 1) }];
                    auto& drawn = group(id, line.Grips.Num(), "Lift carriers", [&]()
                                        { return piece == 0 ? RigidPiece(parts.CarrierAsset, loadModels, -kShankTop, -kDrumEnd)
                                                            : RigidPiece(parts.CarrierAsset, loadModels, -100.0f, -kShankTop); });
                    line.Drawn[piece] = id;
                    drawn.Instances.SetNum(line.FirstCarrier + line.Grips.Num());
                }

                TArray<InstanceData> fixed;
                for (i32 end = 0; end < 2; ++end)
                    AddStation(line, fixed, end);
                // One arm per terminal, and four spokes where the wheel is boxes.
                const i32 signals = 2 + 4 * ((line.Stations[0].Modelled ? 0 : 1) + (line.Stations[1].Modelled ? 0 : 1));
                auto& boxes = group(stations, fixed.Num() + signals, "Bullwheels and signals", [&]()
                                    { return Look{ cube, {} }; });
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
            pose.Seat = seat;
            pose.Delivery = delivery;
            line.LastBoarded = std::min(line.LastBoarded, std::max(age, 0.0));
            const f32 across = line.Tow ? 0.29f : (line.Machine.CarrierCapacity > 1 ? (seat == 0 ? -0.28f : 0.28f) : 0.0f);
            // Chair clip pelvis 0.595 above the root, slats 1.89 below
            // the grip. Keep the same offsets at the start of the ramp.
            const f32 forward = line.Machine.Aerial ? kChairForward : (line.Tow ? -0.26f : 0.12f);
            // Compare distance from this dispatch before wrapping to the
            // carrier ID. Just below zero is the bottom of the lift, even
            // though the wrapped arc is nearly a full circuit.
            const f64 distance = line.Travel + static_cast<f64>(cycles) * pitch;
            const f64 deckDistance = line.Rope.Outgoing() / line.ArcScale;
            pose.Since = distance / speed;
            pose.FromTop = static_cast<f32>((distance - deckDistance) * line.ArcScale) + forward;
            if (line.Bottom.Type == LiftBoarding::Kind::TBar)
            {
                // Drawn down to its riders as it comes past them, wound in behind them at the top.
                const f32 down = LiftBoarding::BarDrawn(static_cast<f32>(distance * line.ArcScale)) *
                                 (1.0f - LiftBoarding::Ease((pose.FromTop - line.Top.Release) / kBarUpMetres));
                line.DrawnDown[id] = std::max(line.DrawnDown[id], down);
            }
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

        void Publish(Scene& scene, u64 record, Line& line)
        {
            const glm::vec4 origin(scene.RebasedToAbsolute(glm::vec3(0)), 0);
            auto moving = *scene.TryGetEntityWithUUID(UUID(line.Moving));
            auto signals = *scene.TryGetEntityWithUUID(UUID(line.Signals));
            auto& carriers = moving.GetComponent<InstancedMeshComponent>();
            auto& wheels = signals.GetComponent<InstancedMeshComponent>();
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
            const auto state = line.Status.State;
            const bool stopped = state == Lifts::LiftState::Stopped;
            const bool testing = state == Lifts::LiftState::TestRun;
            const glm::vec4 signal = stopped ? glm::vec4(0.9f, 0.06f, 0.025f, 1) : testing ? glm::vec4(1, 0.65f, 0.02f, 1)
                                                                                           : glm::vec4(0.1f, 0.6f, 0.28f, 1);
            for (i32 i = 0; i < line.Grips.Num(); ++i)
            {
                auto frame = line.Grips[i];
                if (line.Tow)
                {
                    // Tow handles are authored in real metres with pivot on the rope.
                }
                else if (line.Machine.Aerial)
                    frame = glm::rotate(frame, std::numbers::pi_v<f32>, kUp);
                else
                {
                    // Behind its riders the bar is 0.83 m above the snow. With nobody on it, it is
                    // wound in, going up as well as coming back: who missed one shows.
                    // On a steep side slope either rope can be too low for that. Then the shank
                    // slides up behind the drum and the cable shrinks to nothing, not below.
                    const f32 full = frame[3].y - GroundAt(line, glm::vec3(frame[3])) - 0.83f - kBarDrop;
                    const f32 paid = glm::mix(std::min(full, 0.0f), full, line.DrawnDown.IsValidIndex(i) ? line.DrawnDown[i] : 0.0f);
                    auto cable = glm::translate(frame, glm::vec3(0, -kDrumEnd, 0));
                    cable = glm::scale(cable, glm::vec3(1, std::max(0.01f, 1.0f + paid / (kShankTop - kDrumEnd)), 1));
                    write(*drawn[0], line.FirstCarrier + i, glm::translate(cable, glm::vec3(0, kDrumEnd, 0)), glm::vec4(1));
                    write(*drawn[1], line.FirstCarrier + i, glm::translate(frame, glm::vec3(0, -paid, 0)), glm::vec4(1));
                }
                write(carriers, line.FirstCarrier + i, frame, line.Tow ? kTowHandle : glm::vec4(1));
            }
            carriers.InvalidateMergedCache();
            for (auto* piece : drawn)
            {
                if (piece)
                    piece->InvalidateMergedCache();
            }
            const f32 wheelRadius = WheelRadius(line);
            const f32 spokeLength = 2.0f * (wheelRadius - kRimOffset);
            const auto angle = static_cast<f32>(std::remainder(-line.Travel * line.ArcScale / wheelRadius, 2.0 * std::numbers::pi));
            i32 slot = line.FirstSignal;
            for (i32 end = 0; end < 2; ++end)
            {
                const auto& support = SupportAt(line, end);
                const auto wheel = WheelFrame(line, end);
                for (const auto& part : line.Stations[end].Wheel)
                {
                    auto& batch = scene.TryGetEntityWithUUID(UUID(part.Owner))->GetComponent<InstancedMeshComponent>();
                    write(batch, part.Slot, glm::rotate(wheel, angle, kUp), glm::vec4(1));
                    batch.InvalidateMergedCache();
                }
                for (i32 spoke = 0; spoke < 4 && !line.Stations[end].Modelled; ++spoke)
                {
                    const auto spin = glm::rotate(wheel, angle + static_cast<f32>(spoke) * std::numbers::pi_v<f32> * 0.25f, kUp);
                    write(wheels, slot++, glm::scale(spin, glm::vec3(spokeLength, 0.09f, 0.10f)), spoke == 0 ? kSpokeMark : kSteel);
                }
                // Semaphore pivots from its base at the top of the signal mast, strictly
                // above the bullwheel envelope at every angle (0° stopped, 45° testing, 90° open).
                const f32 maxWheelY = static_cast<f32>(support.Height) + (line.Tow ? kReturnRise : 0.0f);
                const f32 mastTop = maxWheelY + CrownRise(line, end) + kMastClearanceAboveWheel;
                const f32 armAngle = stopped ? 0.0f : testing ? 0.78539816f
                                                              : 1.57079633f;
                auto arm = glm::translate(SupportFrame(line, support), kUp * mastTop);
                arm = glm::rotate(arm, armAngle, glm::vec3(0, 0, 1));
                arm = glm::translate(arm, glm::vec3(kSemaphoreArmLength * 0.5f, 0.0f, 0.0f));
                write(wheels, slot++, glm::scale(arm, glm::vec3(kSemaphoreArmLength, 0.16f, 0.16f)), signal);
                if (line.Labels[end])
                {
                    auto entity = *scene.TryGetEntityWithUUID(UUID(line.Labels[end]));
                    auto& text = entity.GetComponent<UITextComponent>();
                    std::string valley;
                    std::string_view nextText;
                    if (end == 0)
                    {
                        valley = StationSign(record, line);
                        nextText = valley;
                        const glm::vec3 tint = WaitsTooLong(line) ? kLabelAlert : kLabelPanel;
                        auto& panel = entity.GetComponent<UIPanelComponent>();
                        panel.m_BackgroundColor = glm::vec4(tint, panel.m_BackgroundColor.a);
                    }
                    else
                    {
                        nextText = state == Lifts::LiftState::Closing ? "Top - Closing"
                                   : testing                          ? "Top - Test run"
                                   : stopped                          ? "Top - Closed"
                                                                      : "Top - Open";
                    }
                    const f32 fontPx = Accessibility::ResolveFontSize(text.m_FontSize);
                    auto& rect = entity.GetComponent<UIRectTransformComponent>();
                    if (line.LabelText[end] != nextText || std::abs(line.LabelFontPx[end] - fontPx) > 0.25f)
                    {
                        line.LabelText[end].assign(nextText);
                        line.LabelFontPx[end] = fontPx;
                        rect.m_SizeDelta = LabelSize(text.m_FontAsset, fontPx, text.m_Kerning, line.LabelText[end]);
                    }
                }
            }
            wheels.InvalidateMergedCache();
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
                station.Modelled = std::abs(static_cast<f32>(support.Height) - parts.StationRope) <= kStationRopeAgrees;
            }
            const f32 half = 0.5f * line.Gauge;
            const f32 deck = line.Machine.Aerial ? DeckHeight(line, line.Layout.Supports[0], false) : 0.0f;
            line.Bottom = LiftBoarding::PlanValley(line.Machine, half, deck, line.Stations[0].Modelled);
            line.Top = LiftBoarding::PlanSummit(line.Machine, half, line.Stations[1].Modelled);
        }

        // The snow at both stations and under the queue. Read again after every
        // construction edit: a run graded past a station moves it.
        void ReadStationGround(const Scene& scene, const KestrelConstructionComponent& site, Line& line)
        {
            const auto read = [&](const Construction::GroundHeightQuery& ground)
            {
                for (i32 end = 0; end < 2; ++end)
                {
                    auto& station = line.Stations[end];
                    auto& grid = station.Ground;
                    constexpr f32 reach = 18.0f;
                    grid.Step = 2.0f;
                    grid.First = { -reach, end == 0 ? -128.0f : -reach };
                    grid.Across = static_cast<i32>(2.0f * reach / grid.Step) + 1;
                    grid.Down = static_cast<i32>((reach - grid.First.y) / grid.Step) + 1;
                    grid.Heights.SetNum(grid.Across * grid.Down);
                    const f32 c = std::cos(line.Yaw), s = std::sin(line.Yaw);
                    for (i32 row = 0; row < grid.Down; ++row)
                    {
                        for (i32 column = 0; column < grid.Across; ++column)
                        {
                            const f32 x = grid.First.x + grid.Step * static_cast<f32>(column);
                            const f32 z = grid.First.y + grid.Step * static_cast<f32>(row);
                            const glm::vec2 at(station.Origin.x + x * c + z * s, station.Origin.z - x * s + z * c);
                            const auto height = ground ? ground(at) : std::nullopt;
                            grid.Heights[row * grid.Across + column] = height.value_or(station.Origin.y);
                        }
                    }
                }
            };
            if (!Construction::WithGroundHeights(scene, site, Construction::TerrainRead::Preview,
                                                 [&](const auto& query, const auto&, const auto&)
                                                 { read(query); })
                     .Accepted)
                read({});
        }

        // The camera's place in the world, or nothing where there is none to ask
        // (the headless tests) or it has no place (an orthographic view).
        std::optional<glm::vec3> CameraPosition(const Scene& scene)
        {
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
        void ShowAttendant(World& world, const Line& line, const Lifts::Lift& lift)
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
            attendant.Position = line.Stations[0].PointAt({ line.Bottom.Attendant, line.Bottom.AttendantFloor, 0.0f }, line.Yaw);
            attendant.Yaw = line.Yaw + line.Bottom.AttendantYaw;
            attendant.Share = LiftBoarding::AttendantShare(line.Bottom, line.LastBoarded, until, line.RiderTime);
            world.Attendants.Add(attendant);
        }
    } // namespace

    f32 GroundGrid::At(glm::vec2 local) const
    {
        if (Across < 2 || Down < 2)
            return 0.0f;
        const glm::vec2 cell = (local - First) / Step;
        const i32 x = std::clamp(static_cast<i32>(std::floor(cell.x)), 0, Across - 2);
        const i32 z = std::clamp(static_cast<i32>(std::floor(cell.y)), 0, Down - 2);
        const glm::vec2 f = cell - glm::vec2(static_cast<f32>(x), static_cast<f32>(z));
        const f32* row = Heights.GetData() + z * Across + x;
        return glm::mix(glm::mix(row[0], row[1], f.x), glm::mix(row[Across], row[Across + 1], f.x), f.y);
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
        const auto eye = CameraPosition(scene);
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
                // Render resources can disappear in Play. Only a new layout
                // or a rewind invalidates the sampled drive and its riders.
                const bool changeModels = loadModels != (line.Labels[0] != 0);
                if (changeModels || !OwnersIntact(scene, line))
                {
                    repack |= changeModels;
                    Clear(scene, line.Owners);
                    line.Owners.Reset();
                    line.Labels = {};
                    line.LabelText = {};
                    line.LabelFontPx = {};
                    CreateOwners(scene, line, loadModels);
                }
                present.insert(record.Id);
                line.Status = lift ? Lifts::StatusOf(scene, *lift) : Lifts::Status{ Lifts::LiftState::Stopped, Lifts::StopCause::NotInNetwork };
                line.Waiting = lift ? lift->QueueLength() : 0;
                line.Riding = lift ? lift->OnLine() : 0;
                line.WaitSeconds = lift ? Lifts::QueueWaitSeconds(scene, *lift, line.Status.State) : 0;
                Advance(line, lift, now, displayed, static_cast<f64>(record.TestReadyAt) - site->TestDurationSeconds, scene.GetWindSettings());
                if (line.GroundRevision != site->Revision)
                {
                    ReadStationGround(scene, *site, line);
                    line.GroundRevision = site->Revision;
                }
                line.Near = !eye || std::ranges::any_of(line.Stations, [&](const Station& station)
                                                        { return glm::distance(station.Origin, *eye) < kNearMetres; });
                line.DrawnDown.Init(0.0f, line.Grips.Num());
                line.LastBoarded = 1.0e9;
                line.Leaving.Reset();
                if (lift)
                {
                    world.Records.emplace(lift->Id, record.Id);
                    line.Boarded = lift->BoardedToday;
                    if (line.Near && line.Status.State != Lifts::LiftState::TestRun)
                        line.Leaving = LiftBoarding::Forecast(*lift, line.Machine, line.Bottom, lifts->LoadingDisruption, static_cast<u64>(now),
                                                              Lifts::RideSeconds(line.Machine, lift->LengthMetres), line.RiderTime, kForecastSeconds);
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
        for (auto& [id, line] : world.Lines)
            Publish(scene, id, line);
        ResolveLabelCollisions(scene, world);
    }

    std::string StationSign(u64 record, const Line& line)
    {
        const std::string_view alert = WaitsTooLong(line) ? "!  " : "";
        switch (line.Status.State)
        {
            case Lifts::LiftState::Running:
                return std::format("{}Lift #{} open   {}   {} riding", alert, record, GuestFlow::QueueLine(line.Waiting, line.WaitSeconds, true), line.Riding);
            case Lifts::LiftState::Closing:
                return std::format("{}Lift #{} closing   {}", alert, record, GuestFlow::QueueLine(line.Waiting, line.WaitSeconds, true));
            case Lifts::LiftState::TestRun:
            case Lifts::LiftState::Stopped:
                break;
        }
        return std::string(Lifts::Describe(line.Status.Cause));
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
