#pragma once

// =============================================================================
// ReferenceSceneBuilder.h — the ECS -> ReferenceScene adapter (issue #439)
//
// ReferenceScene.h promises this file: the reference path tracer's world is a
// literal-constructible, GL-free description, and a SEPARATE adapter populates
// one from a live `Scene` for raster-vs-reference comparisons. This is that
// adapter. Everything it emits follows one rule, stated in
// docs/agent-rules/reference-path-tracer.md §4 and repeated here because every
// judgement call below descends from it:
//
//     The reference must differ from the raster path in TRANSPORT,
//     never in the LIGHT MODEL (or the material model, or the geometry).
//
// So materials are the raster path's resolved FACTORS (resolution order ==
// SubmeshMaterialResolve.h, the one shared rule every submission path uses),
// lights are packed bit-for-bit the way Scene.cpp fills the MultiLight UBO
// (point AttenuationParams = (1, 0, m_Attenuation, m_Range), spot cones as
// cosines, directional direction passed through with the LightData sign
// convention), and geometry is the same triangle soup the draw call indexes.
//
// TRANSFORM HANDLING — why two paths exist
// ----------------------------------------
// ReferenceScene::AddInstance REJECTS non-uniform scale and mirrored bases,
// loudly and by design (its TMax conversion needs a single scalar). An ECS
// scene is free to author either. The builder therefore classifies every
// entity transform with EXACTLY the acceptance test AddInstance applies:
//
//   * rigid + uniform scale, positive determinant  -> the submesh geometry is
//     added ONCE per distinct (MeshSource, submesh) pair — cached — and each
//     entity becomes an instance with its own transform. Instancing preserved.
//   * anything else (non-uniform scale, mirror)    -> positions AND normals
//     (inverse-transpose, renormalized) are pre-transformed to world space and
//     added as a dedicated geometry under an IDENTITY instance. A mirrored
//     basis also flips triangle winding during the pre-transform, so the
//     winding-derived geometric normals still face outward.
//
// Either way AddInstance's rejection is unreachable: a scene that renders is a
// scene that traces.
//
// BUILD IS DEFERRED AND THE BUILDER IS SINGLE-USE
// -----------------------------------------------
// Add* calls only accumulate. `Build(options)` materialises the ReferenceScene
// (stamping LambertianDiffuseOnly onto every material, asking the injected
// provider for their texture maps, and installing the environment) and consumes
// the builder — geometry buffers are moved out, and every later call is a logged
// no-op. Build a new builder per snapshot.
//
// WHICH POPULATION A BUILD IS IN (issue #869, ADR 0022)
// -----------------------------------------------------
// The options carry two fields that make the emitted world richer than the
// literal-constructible fixtures: a material-map provider and a sky cubemap.
// Both default to absent, and absent reproduces the pre-#869 factor-only,
// uniform-environment world exactly. A build that will be COMPARED against a
// raster path leaves them absent — it must stay inside the subset both worlds
// express, or the comparison starts measuring the scene description instead of
// the transport. A BAKE, whose output is consumed rather than compared, takes
// the richer one.
//
// DETERMINISM
// -----------
// The path tracer's bit-identical-render contract needs stable geometry and
// light ordering. `AddScene` therefore sorts every gathered entity by UUID
// before adding, so two walks of the same scene produce bit-identical
// ReferenceScenes regardless of EnTT pool packing order.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/PathTracing/ReferenceScene.h"
// Entity.h (which pulls Scene.h and Components.h) rather than forward
// declarations: `std::function<bool(Entity)>` needs Entity complete wherever
// the specialization is instantiated, and this adapter's whole purpose is the
// Scene coupling — hiding it behind forward declarations would only move the
// include burden onto every caller.
#include "OloEngine/Scene/Entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/LinkedList.h"

namespace OloEngine
{
    // Scene/SceneLightmapGather.h — forward-declared so this renderer header
    // does not pull the lightmap gather into every path-tracing translation
    // unit; only the definition of the span's element is needed at the call.
    struct LightmapReceiver;
    // Renderer/MaterialOverride.h — an entity's patches, passed by pointer.
    class MaterialOverrideCache;
} // namespace OloEngine

namespace OloEngine::PathTracing
{
    // The maps one resolved Material contributes to its reference twin, in
    // the reference's OWN sampling convention (level 0, bilinear, REPEAT —
    // ADR 0022). Any field may stay null; a null one leaves that slot
    // factor-only.
    struct ReferenceMaterialMaps
    {
        std::shared_ptr<const ReferenceTexture> Albedo;
        std::shared_ptr<const ReferenceTexture> MetallicRoughness;
        std::shared_ptr<const ReferenceTexture> Normal;
        std::shared_ptr<const ReferenceTexture> Emissive;
    };

    // Decodes one Material's textures into ReferenceTextures. Injected rather
    // than called directly because reading a Texture2D's texels means a GPU
    // readback, and ReferenceSceneBuilder must stay GL-free: a headless test
    // supplies synthetic images, the editor supplies
    // ReferenceTextureCapture::MakeMaterialMapProvider(), and a null provider
    // leaves every material factor-only.
    //
    // Called at most once per distinct resolved Material (the builder caches
    // by pointer identity), so caching one image shared by many materials is
    // the provider's job.
    using ReferenceMaterialMapProvider = std::function<ReferenceMaterialMaps(const Material&)>;

    struct ReferenceSceneBuildOptions
    {
        // Uniform environment radiance, used when EnvironmentCubemap is null.
        glm::vec3 EnvironmentRadiance{ 0.0f };

        // The scene's sky, as radiance, captured into the reference's own
        // cubemap sampler (issue #869). Null keeps the uniform environment
        // above — which is what every raster-vs-reference PARITY fixture
        // wants, because it stays inside the subset both worlds express
        // (ADR 0022). A bake wants the real sky.
        std::shared_ptr<const ReferenceEnvironmentCubemap> EnvironmentCubemap;

        // Scales whichever environment applies. Mirrors the raster path's
        // `u_IBLIntensity` — the only environment knob the lit passes consume.
        f32 EnvironmentIntensity = 1.0f;

        // Fills each material's texture slots. Null (the default) leaves every
        // material factor-only, so a fixture that does not opt in traces the
        // pre-#869 world.
        //
        // ONE deliberate exception to that, and it is not gated on this
        // provider: the builder now mirrors the material's glTF alpha mode. A
        // cut-out material traced as a SOLID quad is not "less bounce than
        // reality", it is a wrong occluder casting a shadow the raster path
        // does not — so opting out of maps must not opt out of the cutout. It
        // changes nothing for an opaque material, which every parity fixture
        // in the repo uses, and `AProviderThatSuppliesNoMapsChangesNothingBitForBit`
        // pins the no-op memcmp-exactly for those.
        ReferenceMaterialMapProvider MaterialMapProvider;

        // Forwarded to EVERY emitted material. Transport-isolation mode: see
        // ReferenceMaterial::LambertianDiffuseOnly for when this is legitimate
        // (comparing against a diffuse-only consumer such as DDGI or a
        // lightmap baker) and why it must be used on BOTH sides of a
        // comparison or on neither.
        bool LambertianDiffuseOnly = false;
    };

    class ReferenceSceneBuilder
    {
      public:
        ReferenceSceneBuilder();
        ~ReferenceSceneBuilder();

        ReferenceSceneBuilder(const ReferenceSceneBuilder&) = delete;
        ReferenceSceneBuilder& operator=(const ReferenceSceneBuilder&) = delete;

        // Adds one entity's static geometry: every submesh of `meshSource`,
        // placed by `worldTransform`, with materials resolved exactly the way
        // render submission does (override -> imported-per-submesh -> the
        // engine default; SubmeshMaterialResolve.h). `overrideMaterial` is the
        // entity's MaterialComponent material, or null for none.
        //
        // Submesh::m_Transform is deliberately NOT composed in: the classic
        // MeshComponent draw path ignores it (Renderer3D::DrawMesh submits
        // `cmd->transform = worldTransform` with baseIndex/indexCount only,
        // and the importers bake node transforms into the vertices), so the
        // builder ignores it too — same geometry, same placement.
        //
        // Returns true if at least one submesh contributed triangles; false
        // (adding nothing) for a null/empty meshSource, a non-finite or
        // near-singular transform, or a mesh whose submeshes are all
        // degenerate.
        //
        // `materialPatches` is the entity's MaterialOverridesComponent patches
        // (Scene::PrepareMaterialOverrides for this source, issue #1533), or null:
        // the same precedence step every raster path takes.
        //
        // `tint` multiplies the resolved material's base colour: an
        // InstancedMeshComponent instance's colour (InstanceData::Color.rgb,
        // issue #1691), which the raster and ray-traced frames apply and a bake
        // of that instance therefore has to bounce. White for everything else.
        bool AddMeshEntity(const Ref<MeshSource>& meshSource, const glm::mat4& worldTransform,
                           const Material* overrideMaterial,
                           const MaterialOverrideCache* materialPatches = nullptr,
                           const glm::vec3& tint = glm::vec3(1.0f));

        // Mirror one scene light. Packing matches Scene.cpp's MultiLight UBO
        // fill exactly — same attenuation parameterisation, same cone cosines,
        // same direction conventions (the spot direction goes through the
        // SHARED SanitizeSpotLightDirection in Renderer/LightCommon.h, the
        // same function Scene.cpp's packing calls) — because ReferenceBRDF's
        // CalculateAttenuation / CalculateSpotIntensity are ports of the
        // shader functions that consume that packing. Lights with zero (or
        // negative) intensity are skipped silently: they contribute nothing
        // in either world. Lights carrying any OTHER non-finite value
        // (position, color, intensity, attenuation, range, cone angles, a
        // directional direction) are skipped with a warning — a single NaN
        // here would silently poison every traced texel.
        //
        // `position` is the light's WORLD position and `worldDirection` the
        // spot's direction carried into the world — both from
        // Scene::GetLocalLightWorldPose, the values Scene.cpp packs (#1707).
        // A root light passes its raw Translation and m_Direction, which the
        // two-argument spot overload does.
        void AddDirectionalLight(const DirectionalLightComponent& light);
        void AddPointLight(const PointLightComponent& light, const glm::vec3& position);
        void AddSpotLight(const SpotLightComponent& light, const glm::vec3& position);
        void AddSpotLight(const SpotLightComponent& light, const glm::vec3& position, const glm::vec3& worldDirection);
        void AddSphereAreaLight(const SphereAreaLightComponent& light, const glm::vec3& position);

        // Light acceptance predicates shared with SceneLightmapRuntime's bake
        // signature so a light the builder rejects (non-finite pose/fields or
        // non-positive intensity/radius) affects neither the bake key nor the
        // persisted position table.
        [[nodiscard]] static bool IsDirectionalLightAccepted(const DirectionalLightComponent& light) noexcept;
        [[nodiscard]] static bool IsPointLightAccepted(const PointLightComponent& light,
                                                       const glm::vec3& position) noexcept;
        [[nodiscard]] static bool IsSpotLightAccepted(const SpotLightComponent& light,
                                                      const glm::vec3& position) noexcept;
        [[nodiscard]] static bool IsSphereAreaLightAccepted(const SphereAreaLightComponent& light,
                                                            const glm::vec3& position) noexcept;

        // Convenience: walk a live Scene. Every entity carrying a
        // MeshComponent with a set m_MeshSource — minus skinned entities
        // (SkeletonComponent; the animated path owns those and DDGI likewise
        // excludes them from GI capture) — for which `includeEntity` returns
        // true becomes geometry, transformed by Scene::GetWorldTransform and
        // shaded per its MaterialComponent. Every directional/point/spot
        // light component becomes a light (the predicate does NOT gate
        // lights, only geometry — "static" is a geometry property).
        //
        // An empty `includeEntity` includes every mesh entity.
        //
        // Gathered entities are sorted by UUID before adding — see the
        // determinism note above.
        void AddScene(Scene& scene, const std::function<bool(Entity)>& includeEntity);

        // Capture the world a LIGHTMAP BAKE traces against (issue #867): the
        // geometry is exactly the receiver list the bake is about to consume —
        // instanced placements and model submeshes included, each at its own
        // world transform — plus every scene light, as AddScene adds them.
        //
        // AddScene cannot serve this: it walks MeshComponent entities, so a
        // scene whose static geometry is instanced or virtual would bake against
        // a world those surfaces are missing from. The failure is quiet (less
        // bounce, no occluders) rather than loud, which is exactly why the two
        // walks are one list.
        void AddLightmapReceivers(Scene& scene, std::span<const OloEngine::LightmapReceiver> receivers);

        // The light half of AddScene, on its own. Lights are never gated by a
        // geometry predicate — "static" is a property of geometry.
        void AddSceneLights(Scene& scene);

        // Finalises into a built ReferenceScene (TLAS + emissive list ready to
        // trace) and CONSUMES the builder. Calling anything afterwards is a
        // logged no-op; a second Build returns an empty scene.
        [[nodiscard]] ReferenceScene Build(const ReferenceSceneBuildOptions& options);

        // ---- introspection (tests) ------------------------------------------

        [[nodiscard]] sizet GetPendingGeometryCount() const
        {
            return m_Geometries.Num();
        }
        [[nodiscard]] sizet GetPendingInstanceCount() const
        {
            return m_Instances.Num();
        }
        [[nodiscard]] sizet GetPendingLightCount() const
        {
            return m_Lights.Num();
        }
        [[nodiscard]] bool IsConsumed() const
        {
            return m_Consumed;
        }

      private:
        template<typename>
        friend struct OloEngine::TIsTriviallyRelocatable;
        struct PendingGeometry
        {
            TArray<Vertex> Vertices;
            TArray<u32> Indices;
        };

        struct PendingInstance
        {
            u32 GeometryIndex = 0;
            u32 MaterialIndex = 0;
            glm::mat4 Transform{ 1.0f };
        };

        // One entry per distinct (resolved Material object, tint) pair. The
        // Material is told apart by pointer identity — the resolution rule
        // hands back stable references into the MaterialComponent /
        // MeshSource / builder default, all of which outlive the walk — and
        // the tint by its bits, so every untinted use of a material shares one
        // entry as before and each instance colour gets its own.
        [[nodiscard]] u32 ResolveMaterialIndex(const Material& material, const glm::vec3& tint);

        // Shared-geometry path: extract submesh `submeshIndex` of `meshSource`
        // in mesh-local space, once per distinct (MeshSource, submesh) pair.
        // Returns the pending geometry index, or u32(-1) if the submesh has no
        // valid triangles (the failure is cached too, so it warns once).
        [[nodiscard]] u32 GetOrAddSharedGeometry(const MeshSource& meshSource, u32 submeshIndex);

        // Resolved materials, stored directly as ReferenceMaterial. Their
        // LambertianDiffuseOnly stays at its default here — that is a
        // Build-time option, stamped onto every entry when Build() runs.
        TDoubleLinkedList<ReferenceMaterial> m_MaterialStorage;
        TArray<ReferenceMaterial*> m_Materials;
        // The Material each entry was resolved from, parallel to m_Materials.
        // Build() hands these to ReferenceSceneBuildOptions::MaterialMapProvider;
        // m_MaterialCache already keys on the same pointers, so this stores no
        // reference the builder did not already hold.
        TArray<const Material*> m_MaterialSources;
        TArray<PendingGeometry> m_Geometries;
        TArray<PendingInstance> m_Instances;
        TArray<ReferenceLight> m_Lights;

        using MaterialCacheKey = std::pair<const Material*, std::array<u32, 3>>;
        std::map<MaterialCacheKey, u32> m_MaterialCache;
        std::map<std::pair<const MeshSource*, u32>, u32> m_GeometryCache;

        // The engine-default PBR material, mirrored from Scene.cpp's (file-
        // static, inaccessible) GetDefaultMaterial: CreatePBR(0.8 grey,
        // metallic 0, roughness 0.5). Owned here so the resolved reference
        // stays valid for the pointer-keyed material cache.
        Ref<Material> m_DefaultMaterial;

        bool m_Consumed = false;
    };
} // namespace OloEngine::PathTracing

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<PathTracing::ReferenceSceneBuilder::PendingGeometry>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(PathTracing::ReferenceSceneBuilder::PendingGeometry::Vertices)>::Value &&
                                      TIsTriviallyRelocatable<decltype(PathTracing::ReferenceSceneBuilder::PendingGeometry::Indices)>::Value;
    };
} // namespace OloEngine
