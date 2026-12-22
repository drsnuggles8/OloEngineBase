#include "OloEnginePCH.h"

#include "Kestrel/Signs/PisteSigns.h"

#include "Kestrel/Signs/SignEdits.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace Kestrel::Signs
{
    using namespace OloEngine;

    namespace
    {
        constexpr glm::vec3 kUp(0.0f, 1.0f, 0.0f);
        // Terrain that cannot be read yet (a scene still loading) is asked again this often.
        constexpr u32 kRetryFrames = 30;

        // Registry handles of the blank models of Assets/Models/Piste.
        struct Part
        {
            std::string_view Path;
            u64 Asset;
        };
        constexpr std::array<Part, kRunStyleCount> kMarkerParts{ {
            { "Models/Piste/PisteMarker/PisteMarkerBlueBlank.gltf", 18432644515476644796ull },
            { "Models/Piste/PisteMarker/PisteMarkerRedBlank.gltf", 7637912520849141318ull },
            { "Models/Piste/PisteMarker/PisteMarkerBlackBlank.gltf", 11394839681044339107ull },
        } };
        constexpr std::array<Part, kStyleCount> kBoardParts{ {
            { "Models/Piste/ArrowBoard/ArrowBoardBlue.gltf", 10924541638474743718ull },
            { "Models/Piste/ArrowBoard/ArrowBoardRed.gltf", 14761931372964179029ull },
            { "Models/Piste/ArrowBoard/ArrowBoardBlack.gltf", 15536331140589108818ull },
            { "Models/Piste/ArrowBoard/ArrowBoardPlain.gltf", 9880556211942655641ull },
        } };
        constexpr Part kPolePart{ "Models/Piste/ArrowBoard/SignpostPole.gltf", 355531397641761326ull };
        constexpr Part kRopePart{ "Models/Piste/ClosedRope/ClosedRope.gltf", 9521764670276590973ull };
        // The closure board hangs in the middle of the rope model (build_closed_rope.py): what of
        // the model lies in this box belongs to it, the rest is rope and pickets.
        constexpr f32 kClosureHalfWidth = 0.35f;
        constexpr f32 kClosureTop = 0.85f;

        Ref<MeshSource> LoadPart(const Part& part)
        {
            auto model = Project::HasAssetManager() ? AssetManager::GetAsset<MeshSource>(AssetHandle(part.Asset)) : Ref<MeshSource>{};
            if (!model)
                OLO_CORE_ERROR("[Kestrel] Signs: '{}' could not be loaded; these signs are not drawn", part.Path);
            return model;
        }

        Ref<MeshSource> MakeMesh(Triangles triangles)
        {
            if (triangles.Indices.IsEmpty())
                return {};
            Submesh whole;
            whole.m_IndexCount = static_cast<u32>(triangles.Indices.Num());
            whole.m_VertexCount = static_cast<u32>(triangles.Vertices.Num());
            auto mesh = Ref<MeshSource>::Create(std::move(triangles.Vertices), std::move(triangles.Indices));
            mesh->AddSubmesh(whole);
            mesh->Build();
            return mesh;
        }

        std::span<const Vertex> VerticesOf(const MeshSource& model)
        {
            return { model.GetVertices().GetData(), static_cast<sizet>(model.GetVertices().Num()) };
        }
        std::span<const u32> IndicesOf(const MeshSource& model)
        {
            return { model.GetIndices().GetData(), static_cast<sizet>(model.GetIndices().Num()) };
        }

        // A model of one material, open where its texts go, and where they lie on the sheet.
        World::Look OpenModel(const Part& part, std::span<const Field> fields, TArray<FieldUv>& uvs)
        {
            uvs.Reset();
            const auto model = LoadPart(part);
            if (!model)
                return {};
            for (const Field& field : fields)
            {
                const auto uv = MapField(VerticesOf(*model), IndicesOf(*model), field);
                if (!uv)
                {
                    OLO_CORE_ERROR("[Kestrel] Signs: '{}' has no painted surface under one of its text fields; it stays without text", part.Path);
                    uvs.Reset();
                    break;
                }
                uvs.Add(*uv);
            }
            const auto cut = uvs.IsEmpty() ? std::span<const Field>{} : fields;
            return { MakeMesh(CutFields(VerticesOf(*model), IndicesOf(*model), cut)), model->GetImportedMaterialForSubmesh(0) };
        }

        // The triangles of one submesh that `keep` takes, by their middle.
        template<typename Keep>
        World::Look Piece(const MeshSource& model, i32 submesh, const Keep& keep)
        {
            const auto& part = model.GetSubmeshes()[submesh];
            const auto& all = model.GetVertices();
            const auto& order = model.GetIndices();
            Triangles out;
            std::unordered_map<u32, u32> kept;
            const u32 end = part.m_BaseIndex + part.m_IndexCount;
            for (u32 i = part.m_BaseIndex; i + 2 < end; i += 3)
            {
                const std::array<u32, 3> corners{ order[static_cast<i32>(i)], order[static_cast<i32>(i + 1)], order[static_cast<i32>(i + 2)] };
                const glm::vec3 middle = (all[static_cast<i32>(corners[0])].Position + all[static_cast<i32>(corners[1])].Position +
                                          all[static_cast<i32>(corners[2])].Position) /
                                         3.0f;
                if (!keep(middle))
                    continue;
                for (const u32 corner : corners)
                {
                    const auto [slot, fresh] = kept.try_emplace(corner, static_cast<u32>(out.Vertices.Num()));
                    if (fresh)
                        out.Vertices.Add(all[static_cast<i32>(corner)]);
                    out.Indices.Add(slot->second);
                }
            }
            return { MakeMesh(std::move(out)), model.GetImportedMaterialForSubmesh(static_cast<u32>(submesh)) };
        }

        void LoadRope(World::Models& models)
        {
            const auto model = LoadPart(kRopePart);
            if (!model)
                return;
            const auto& parts = model->GetSubmeshes();
            if (parts.Num() != 2)
            {
                OLO_CORE_ERROR("[Kestrel] Signs: '{}' has {} materials, not 2; closed runs have no rope", kRopePart.Path, parts.Num());
                return;
            }
            // Its painted picture is two triangles, everything else is of the other material.
            const i32 wood = parts[0].m_IndexCount > parts[1].m_IndexCount ? 0 : 1;
            const auto ofBoard = [](glm::vec3 p)
            { return std::abs(p.x) < kClosureHalfWidth && p.y < kClosureTop; };
            models.Rope = Piece(*model, wood, [&](glm::vec3 p)
                                { return !ofBoard(p); });
            models.Closure[0] = Piece(*model, wood, ofBoard);
            models.Closure[1] = Piece(*model, 1 - wood, [](glm::vec3)
                                      { return true; });
        }

        bool ReadMap(const Ref<Texture2D>& map, std::string_view what, Picture& out)
        {
            TArray64<u8> texels;
            if (!map || !map->GetData(texels))
            {
                OLO_CORE_ERROR("[Kestrel] Signs: the boards' {} map cannot be read back", what);
                return false;
            }
            out.Width = map->GetWidth();
            out.Height = map->GetHeight();
            const i64 count = static_cast<i64>(out.Width) * out.Height;
            const i64 channels = count > 0 ? texels.Num() / count : 0;
            if (channels * count != texels.Num() || channels < 2 || channels > 4)
            {
                OLO_CORE_ERROR("[Kestrel] Signs: the boards' {} map reads back as {} bytes for {} x {} texels", what, texels.Num(), out.Width, out.Height);
                return false;
            }
            if (channels == 4)
            {
                out.Texels = std::move(texels);
                return true;
            }
            out.Texels.SetNumZeroed(count * 4);
            for (i64 i = 0; i < count; ++i)
            {
                for (i64 channel = 0; channel < channels; ++channel)
                    out.Texels[i * 4 + channel] = texels[i * channels + channel];
                out.Texels[i * 4 + 3] = 255;
            }
            return true;
        }

        void LoadModels(World::Models& models)
        {
            models.Tried = true;
            for (u32 style = 0; style < kRunStyleCount; ++style)
                models.Markers[style] = OpenModel(kMarkerParts[style], MarkerFields(static_cast<Style>(style)), models.MarkerUvs[style]);
            for (u32 style = 0; style < kStyleCount; ++style)
                models.Boards[style] = OpenModel(kBoardParts[style], BoardFields(static_cast<Style>(style)), models.BoardUvs[style]);
            TArray<FieldUv> none;
            models.Pole = OpenModel(kPolePart, {}, none);
            LoadRope(models);
            // Every blank model is painted from this one sheet.
            const auto& paint = models.Boards[0].Paint;
            if (!paint)
                return;
            Sheet sheet;
            if (ReadMap(paint->GetAlbedoMap(), "colour", sheet.Colour) && ReadMap(paint->GetNormalMap(), "normal", sheet.Normal) &&
                ReadMap(paint->GetMetallicRoughnessMap(), "roughness", sheet.Orm))
                models.Paints = std::move(sheet);
        }

        Ref<Texture2D> Upload(const Picture& picture, bool srgb)
        {
            TextureSpecification spec;
            spec.Width = picture.Width;
            spec.Height = picture.Height;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = true;
            spec.SRGB = srgb;
            auto texture = Texture2D::Create(spec);
            if (!texture || !texture->TrySetData(const_cast<u8*>(picture.Texels.GetData()), static_cast<u32>(picture.Texels.Num())))
                return {};
            return texture;
        }

        // Paints the atlas and gives every wording the quads that show it.
        void PaintTexts(World& world, const std::map<Wording, TArray<World::Place>>& wanted)
        {
            const auto& models = world.Library;
            const bool same = world.TextPaint && world.Texts.size() == wanted.size() &&
                              std::ranges::equal(world.Texts, wanted, [](const auto& a, const auto& b)
                                                 { return a.first.Order() == b.first.Order(); });
            if (same)
                return;
            world.Texts.clear();
            world.TextPaint = {};

            std::vector<Request> requests;
            struct Quads
            {
                const Wording* Text;
                std::span<const Field> Fields;
                i32 First;
            };
            std::vector<Quads> quads;
            for (const auto& [wording, places] : wanted)
            {
                const auto style = static_cast<sizet>(wording.Colour);
                const auto& uvs = wording.Marker ? models.MarkerUvs[style] : models.BoardUvs[style];
                const auto fields = wording.Marker ? MarkerFields(wording.Colour) : BoardFields(wording.Colour);
                if (uvs.Num() != static_cast<i32>(fields.size()))
                    continue;
                quads.push_back({ &wording, fields, static_cast<i32>(requests.size()) });
                for (i32 i = 0; i < uvs.Num(); ++i)
                    requests.push_back({ uvs[i], fields[static_cast<sizet>(i)], fields[static_cast<sizet>(i)].IsNumber ? std::format("{}", wording.Number) : wording.Text });
            }
            if (requests.empty())
                return;
            // Without an atlas the quads show the sheet's own blank fields: signs without
            // names, but whole ones.
            world.TextPaint = models.Boards[0].Paint;
            std::string reason = "the boards' own maps are missing";
            const auto atlas = models.Paints.IsValid() ? PaintAtlas(models.Paints, requests, reason) : std::nullopt;
            bool painted = false;
            if (atlas)
            {
                const auto colour = Upload(atlas->Colour, true);
                const auto normal = Upload(atlas->Normal, false);
                const auto orm = Upload(atlas->Orm, false);
                painted = colour && normal && orm;
                if (painted)
                {
                    world.TextPaint = Material::Copy(models.Boards[0].Paint, "Kestrel sign texts");
                    world.TextPaint->SetAlbedoMap(colour);
                    world.TextPaint->SetNormalMap(normal);
                    world.TextPaint->SetMetallicRoughnessMap(orm);
                    if (world.TextPaint->GetAOMap())
                        world.TextPaint->SetAOMap(orm);
                }
                else
                    reason = std::format("no texture of {} x {}", atlas->Colour.Width, atlas->Colour.Height);
            }
            if (!painted)
                OLO_CORE_ERROR("[Kestrel] Signs: the names could not be painted: {}", reason);
            for (const Quads& set : quads)
            {
                Triangles mesh;
                for (sizet i = 0; i < set.Fields.size(); ++i)
                {
                    const sizet request = static_cast<sizet>(set.First) + i;
                    AddQuad(mesh, set.Fields[i], painted ? atlas->Tiles[static_cast<i32>(request)] : Tile{ requests[request].Uv });
                }
                world.Texts.emplace(*set.Text, MakeMesh(std::move(mesh)));
            }
        }

        void ClearBatches(Scene& scene, World& world)
        {
            for (const auto& batch : world.Batches)
            {
                if (auto owner = scene.TryGetEntityWithUUID(UUID(batch.Owner)))
                    scene.DestroyEntity(*owner);
            }
            world.Batches.clear();
            world.Selected = false;
        }

        void AddBatches(Scene& scene, World& world, const char* name, const World::Look& look, const TArray<World::Place>& places)
        {
            constexpr i32 limit = CommandBucketConfig::kMaxDispatchableMeshInstances;
            if (world.WithModels && !look.Mesh)
                return; // reported when it failed to load
            for (i32 first = 0; first < places.Num(); first += limit)
            {
                Entity owner = scene.CreateEntity(name);
                scene.MarkRuntimeOwned(owner);
                auto& component = owner.AddComponent<InstancedMeshComponent>();
                component.UseGPUSceneHistory = true;
                component.MeshSource = look.Mesh;
                component.OverrideMaterial = look.Paint;
                World::Batch batch;
                batch.Owner = static_cast<u64>(owner.GetUUID());
                batch.Places.Append(places.GetData() + first, std::min(limit, places.Num() - first));
                world.Batches.push_back(std::move(batch));
            }
        }

        // One batch per model and per wording, from the layout.
        void MakeBatches(Scene& scene, World& world)
        {
            ClearBatches(scene, world);
            const Layout& signs = world.Signs;
            std::array<TArray<World::Place>, kRunStyleCount> markers;
            std::array<TArray<World::Place>, kStyleCount> boards;
            TArray<World::Place> poles;
            TArray<World::Place> ropes;
            TArray<World::Place> closures;
            std::map<Wording, TArray<World::Place>> texts;
            for (const Marker& marker : signs.Markers)
            {
                const World::Place place{ marker.Position, marker.Yaw };
                markers[static_cast<sizet>(marker.Colour)].Add(place);
                texts[{ true, marker.Colour, marker.Number, {} }].Add(place);
            }
            for (const Signpost& post : signs.Posts)
            {
                poles.Add({ post.Position, post.Yaw });
                for (const Board& board : post.Boards)
                {
                    const World::Place place{ post.Position + kUp * board.Height, board.Yaw };
                    boards[static_cast<sizet>(board.Colour)].Add(place);
                    texts[{ false, board.Colour, board.Number, board.Text.ToStdString() }].Add(place);
                }
            }
            for (const RopePiece& rope : signs.Ropes)
            {
                ropes.Add({ rope.Position, rope.Yaw });
                if (rope.WithBoard)
                    closures.Add({ rope.Position, rope.Yaw });
            }

            if (world.WithModels)
            {
                if (!world.Library.Tried)
                    LoadModels(world.Library);
                PaintTexts(world, texts);
            }
            const auto& models = world.Library;
            for (u32 style = 0; style < kRunStyleCount; ++style)
                AddBatches(scene, world, "Piste markers", models.Markers[style], markers[style]);
            for (u32 style = 0; style < kStyleCount; ++style)
                AddBatches(scene, world, "Signpost boards", models.Boards[style], boards[style]);
            AddBatches(scene, world, "Signposts", models.Pole, poles);
            AddBatches(scene, world, "Closed run ropes", models.Rope, ropes);
            for (const auto& part : models.Closure)
                AddBatches(scene, world, "Closed run boards", part, closures);
            for (const auto& [wording, places] : texts)
            {
                World::Look look;
                if (const auto it = world.Texts.find(wording); it != world.Texts.end())
                    look = { it->second, world.TextPaint };
                AddBatches(scene, world, "Sign texts", look, places);
            }
        }

        std::optional<glm::vec3> CameraPosition(const Scene& scene)
        {
            const Entity camera = scene.GetPrimaryCameraEntity();
            if (!camera)
                return {};
            const glm::vec3 at(scene.GetWorldTransform(static_cast<entt::entity>(camera))[3]);
            if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
                return {};
            return scene.RebasedToAbsolute(at);
        }

        // Hands the signs near the camera to the renderer (all of them without one). False
        // when a batch's entity is gone.
        bool Select(Scene& scene, World& world, const std::optional<glm::vec3>& camera)
        {
            const bool unmoved = world.Selected && camera.has_value() == world.SelectedAt.has_value() &&
                                 (!camera || glm::distance(*camera, *world.SelectedAt) < kReselectMetres);
            for (auto& batch : world.Batches)
            {
                auto owner = scene.TryGetEntityWithUUID(UUID(batch.Owner));
                if (!owner || !owner->HasComponent<InstancedMeshComponent>())
                    return false;
                if (unmoved)
                    continue;
                auto& component = owner->GetComponent<InstancedMeshComponent>();
                component.Instances.Reset();
                for (i32 i = 0; i < batch.Places.Num(); ++i)
                {
                    const auto& place = batch.Places[i];
                    if (camera && glm::distance(*camera, place.Position) > kViewMetres + kReselectMetres)
                        continue;
                    const auto transform = glm::rotate(glm::translate(glm::mat4(1.0f), scene.AbsoluteToRebased(place.Position)), place.Yaw, kUp);
                    component.Instances.Add(MakeRopeInstance(static_cast<u64>(i) + 1, transform, glm::vec4(1.0f)));
                }
                component.InvalidateMergedCache();
            }
            if (!unmoved)
            {
                world.SelectedAt = camera;
                world.Selected = true;
            }
            return true;
        }
    } // namespace

    void Present(Scene& scene, World& world, bool loadModels)
    {
        OLO_PERF_SCOPE_AUTO("Kestrel.Signs");
        const u64 key = SourceKey(scene);
        bool remake = world.WithModels != loadModels;
        if ((!world.Built || key != world.SourceKey) && (world.RetryIn == 0 || --world.RetryIn == 0))
        {
            Layout signs;
            world.Built = BuildLayout(scene, signs);
            world.SourceKey = key;
            if (world.Built)
            {
                // Most changes to a resort leave its signs alone.
                const u64 fingerprint = signs.Fingerprint();
                remake |= fingerprint != world.Fingerprint;
                world.Fingerprint = fingerprint;
                world.Signs = std::move(signs);
            }
            else
                world.RetryIn = kRetryFrames;
        }
        world.WithModels = loadModels;
        const auto camera = CameraPosition(scene);
        if (remake)
            MakeBatches(scene, world);
        if (!Select(scene, world, camera))
        {
            MakeBatches(scene, world);
            (void)Select(scene, world, camera);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        RegisterEdits(registry);
        for (const auto& part : kMarkerParts)
            registry.AddPackagedContent(std::string(part.Path));
        for (const auto& part : kBoardParts)
            registry.AddPackagedContent(std::string(part.Path));
        registry.AddPackagedContent(std::string(kPolePart.Path));
        registry.AddPackagedContent(std::string(kRopePart.Path));
    }
} // namespace Kestrel::Signs
