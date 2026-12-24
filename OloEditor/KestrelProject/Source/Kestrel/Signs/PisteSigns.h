#pragma once

// Puts the slopes' signs on screen (#2186): SignLayout says which stand where, SignModels
// writes on them, this file owns the scene entities that draw them. Every kind of model is
// one instanced batch and every distinct text one more, so a thousand markers are a handful
// of draws. Only the signs near the camera are handed to the renderer: a marker's disc is
// about a pixel wide at kViewMetres.
//
// Presentation only. It reads the simulation, saves nothing and changes nothing.

#include "Kestrel/Signs/SignLayout.h"
#include "Kestrel/Signs/SignModels.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"

#include <glm/glm.hpp>

#include <array>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Signs
{
    // Signs nearer than this are always drawn.
    inline constexpr f32 kViewMetres = 450.0f;
    // The camera moves this far before the drawn set is chosen again; the set reaches that
    // much further, so nothing appears inside kViewMetres.
    inline constexpr f32 kReselectMetres = 25.0f;

    // One text on one kind of model.
    struct Wording
    {
        bool Marker = false;
        Style Colour = Style::Blue;
        u32 Number = 0;
        std::string Text; // a run's name, or where a plain board leads

        [[nodiscard]] auto Order() const
        {
            return std::tie(Marker, Colour, Number, Text);
        }
        [[nodiscard]] bool operator<(const Wording& other) const
        {
            return Order() < other.Order();
        }
    };

    struct World
    {
        // A mesh and the one material its batch draws it with.
        struct Look
        {
            OloEngine::Ref<OloEngine::MeshSource> Mesh;
            OloEngine::Ref<OloEngine::Material> Paint;
        };

        // The blank models, cut open where they take a text. Loaded once.
        struct Models
        {
            bool Tried = false;
            std::array<Look, kRunStyleCount> Markers;
            std::array<Look, kStyleCount> Boards;
            Look Pole;
            Look Rope;
            std::array<Look, 2> Closure; // the board on the rope: its wood and its picture
            // What was cut out of them, one per field; empty when a model has not all of them.
            std::array<std::vector<FieldSurface>, kRunStyleCount> MarkerFaces;
            std::array<std::vector<FieldSurface>, kStyleCount> BoardFaces;
            Sheet Paints;
        };

        struct Place
        {
            glm::vec3 Position{ 0.0f }; // absolute metres
            f32 Yaw = 0.0f;
            f32 Slope = 0.0f;   // the ground's rise for each metre towards the model's +X
            bool Hangs = false; // from the rope over that ground, not on it
        };

        // One scene entity with an InstancedMeshComponent.
        struct Batch
        {
            u64 Owner = 0;
            OloEngine::TArray<Place> Places;
        };

        Models Library;
        Layout Signs;
        u64 SourceKey = 0;
        u64 Fingerprint = 0;
        bool Built = false;      // Signs is the layout of SourceKey
        bool WithModels = false; // the batches draw meshes (not in a headless run)
        u32 RetryIn = 0;         // frames until unreadable ground is asked again
        std::vector<Batch> Batches;
        std::optional<glm::vec3> SelectedAt; // the camera's absolute position then
        bool Selected = false;

        // The texts painted now, each with the material of its page, kept while only the
        // places change.
        std::map<Wording, Look> Texts;
    };

    // Once per displayed frame. `loadModels` false leaves the batches without meshes
    // (headless tests); the places are the same.
    void Present(OloEngine::Scene& scene, World& world, bool loadModels);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Signs
