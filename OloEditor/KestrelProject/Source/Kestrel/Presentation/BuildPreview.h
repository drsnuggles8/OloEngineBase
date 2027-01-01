#pragma once

// Placement preview for buildings and lifts (issue #2287 item 3): shows the real
// model of what will be built, in transparent grey when valid and transparent red
// when refused, at the exact place, height and heading it will stand at.
//
// Presentation only: every entity is runtime-owned (never saved, never digested),
// casts no shadow, carries no physics collider (blocks no pointer picking), and is
// destroyed when the tool closes. Models are preloaded during world start so the
// first preview does not stall the game thread; if a handle is unavailable, no mesh
// is spawned (the pad outline remains visible) and the miss is logged once per handle.
// Script bindings queue preview requests and PresentFrame applies entity creation
// and destruction outside the script iteration.
//
// Covered parts (buried in a slope, behind grass, or overlapping an existing
// building) are drawn faintly by a second pass without depth test at low alpha so
// the player always sees the full silhouette and exact placement.

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Material.h"

#include <glm/glm.hpp>

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class GameModuleRegistry;
    class MeshSource;
    class Scene;
} // namespace OloEngine

namespace Kestrel::BuildPreview
{
    // Transparent slate grey when valid, transparent red when refused.
    // Primary pass (depth-tested) plus faint covered pass (depth test off).
    // Dark slate albedo + higher alpha keeps clear contrast against sunlit winter snow
    // while remaining translucent over grass and dark trees.
    inline constexpr glm::vec4 kValidColor{ 0.08f, 0.10f, 0.13f, 0.68f };
    inline constexpr glm::vec4 kInvalidColor{ 0.85f, 0.10f, 0.06f, 0.66f };
    inline constexpr glm::vec4 kValidCoveredColor{ 0.08f, 0.10f, 0.13f, 0.28f };
    inline constexpr glm::vec4 kInvalidCoveredColor{ 0.90f, 0.12f, 0.06f, 0.32f };

    // Tower preview heights are quantized to this step (metres) so dragging does not
    // rebuild a new mesh every centimetre; the cache is capped at kMaxCachedTowers.
    inline constexpr f32 kTowerHeightStepMetres = 0.25f;
    inline constexpr sizet kMaxCachedTowers = 64;

    // Pure placement plan for a building, matching KestrelConstruction::PlanVisual:
    // base down at the footprint (absoluteBase), scaled from authored Size, with
    // SnowMesh when snow lies on the roof and Mesh otherwise.
    struct BuildingPlan
    {
        u64 ModelHandle = 0;
        glm::vec3 Translation{ 0.0f }; // rebased scene coordinates, base down
        glm::vec3 Scale{ 1.0f };
        f32 Heading = 0.0f;
        bool RoofSnow = false;
    };

    // Configures `material` for a see-through placement preview on Forward, Forward+
    // and Deferred (OpenGL and Vulkan): alpha-blended, no shadow casting.
    // `coveredPass` disables depth test and uses low alpha for parts behind terrain/buildings.
    void ConfigureMaterial(OloEngine::Material& material, bool valid, bool coveredPass = false);

    // Parses a Mesh / SnowMesh handle field from a Building definition; 0 for "0" or absent.
    [[nodiscard]] u64 ParseMeshHandle(const OloEngine::ContentDefinition& definition, std::string_view field);

    // Computes the exact model handle and rebased transform a finished building would get.
    [[nodiscard]] BuildingPlan PlanBuilding(const OloEngine::Scene& scene, OloEngine::ContentRef definition,
                                            const glm::vec3& absoluteBase, f32 heading = 0.0f);

    // Shows or updates the building preview at `absoluteBase` (floor position) and `heading`.
    // Returns true when the real model is ready and displayed; false while waiting for
    // async loading or when no model is available (caller keeps only the outline).
    bool ShowBuilding(OloEngine::Scene& scene, OloEngine::ContentRef definition,
                      const glm::vec3& absoluteBase, f32 heading, bool valid, bool loadModels = true);

    // One support of a lift being placed: pivot on the ground, rope height above it,
    // and heading up the line (matching LiftVisuals::SupportFrame).
    struct LiftSupport
    {
        glm::vec3 Pivot{ 0.0f };
        f32 Height = 0.0f;
        f32 Heading = 0.0f;
    };

    // Where the classes of a ski school practise, for the placement preview and for a school that is selected.
    struct Practice
    {
        bool Known = false; // false for anything but a ski school, and before the forest has loaded
        u32 Groups = 0;     // groups of pupils the school begins with, or has
        // The ground of each of them that has one: four corners in order round it, on the snow, absolute metres.
        std::vector<std::array<glm::vec3, 4>> Meadows;

        [[nodiscard]] bool Found() const
        {
            return Meadows.size() == Groups;
        }
        // In words, for the tool's line.
        [[nodiscard]] std::string Describe() const;
    };
    // For a school that would be built at `absoluteBase`. It asks the same search as the lessons (GuestCrowd::MeadowFor).
    [[nodiscard]] Practice PracticeAt(const OloEngine::Scene& scene, OloEngine::ContentRef definition, const glm::vec3& absoluteBase, f32 heading);
    // For one that stands: where its lessons are.
    [[nodiscard]] Practice PracticeOf(const OloEngine::Scene& scene, u64 school);

    // Destroys the building preview entities in `scene`.
    void HideBuilding(OloEngine::Scene& scene);

    // Shows or updates the lift preview (real station and fitted tower models in transparent
    // grey/red, plus the rope as a line between support tops). Returns the number of supports
    // staged (0 when hidden or invalid input).
    i32 ShowLift(OloEngine::Scene& scene, OloEngine::ContentRef type,
                 std::span<const LiftSupport> supports, bool valid, bool loadModels = true);

    // Destroys all lift preview entities (stations, towers, rope) in `scene` and drops the fitted-tower cache.
    void HideLift(OloEngine::Scene& scene);

    // Destroys all preview entities in `scene` and clears active preview state.
    void Hide(OloEngine::Scene& scene);

    // Preloads every building and lift preview model referenced by `scene`'s content
    // during resort startup so the first placement preview never stalls the game thread.
    // Returns the number of unique models loaded/cached.
    u32 PreloadModels(OloEngine::Scene& scene);

    // Drains queued script preview requests (entity creation/destruction) outside the
    // script iteration, from FramePresentation.
    void PresentFrame(OloEngine::Scene& scene);

    // Queues a building preview request (as the script binding does) without touching EnTT
    // until PresentFrame runs. Returns true when the model is already cached.
    bool QueueBuilding(OloEngine::Scene& scene, OloEngine::ContentRef definition,
                       const glm::vec3& absoluteBase, f32 heading, bool valid);

    // Queues hiding the building preview (as the script binding does).
    void QueueHideBuilding(OloEngine::Scene& scene);

    // Injects an in-memory mesh into `scene`'s preview cache (for headless tests without an AssetManager).
    void CacheModelForTest(OloEngine::Scene& scene, u64 handle, const OloEngine::Ref<OloEngine::MeshSource>& model);

    // Number of height-fitted tower meshes currently cached in `scene` (for tests).
    [[nodiscard]] sizet FittedTowerCacheSize(const OloEngine::Scene& scene);

    // Clears cached models and pending log tracking owned by `scene`.
    void ClearCache(OloEngine::Scene& scene);

    // Registers script internal calls for the C# build tools.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::BuildPreview
