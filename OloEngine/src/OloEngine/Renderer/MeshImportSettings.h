#pragma once

#include "OloEngine/Core/Base.h"

#include <optional>
#include <string>
#include <string_view>

// Per-mesh import settings (#1930): the saved auto-LOD settings of one model file.
//
// The sidecar sits next to the model, like a texture's (TextureImportSettings.h), and shares its
// ".oloimport" extension: "Assets/Models/Hut/Hut.gltf" -> "Assets/Models/Hut/Hut.gltf.oloimport".
//
//     MeshImportSettings:
//       Version: 1              # required; the only version this build reads
//       AutoLOD:
//         Enabled: true         # false: import without a generated LOD chain
//         PruneIslands: true    # remove small disconnected parts first (kit-built models)
//         MaxStepError: 0.5     # see MeshOptimization::AutoLODSettings
//         MinTriangleCount: 32
//
// Every field but Version is optional; an omitted one keeps the process-wide value
// (ModelImporter::GetAutoLODConfig). MeshSourceSerializer reads the sidecar when it imports the
// model and keeps it on the MeshSource (MeshSource::GetImportSettings), which the asset pack
// carries, so ModelImporter::EnsureAutoLODGroup builds the same chain in the editor and in a
// packaged game, and AssetValidation measures that chain. A sidecar that does not parse is an
// error logged with its path, and the model imports with the process-wide settings.
namespace OloEngine
{
    namespace MeshOptimization
    {
        struct AutoLODSettings;
    }

    struct MeshImportSettings
    {
        std::optional<bool> AutoLODEnabled;
        std::optional<bool> PruneIslands;
        std::optional<f32> MaxStepError;
        std::optional<u32> MinTriangleCount;

        // Overwrite the fields this sidecar sets.
        void ApplyTo(MeshOptimization::AutoLODSettings& settings) const;

        [[nodiscard]] bool IsEmpty() const
        {
            return !AutoLODEnabled && !PruneIslands && !MaxStepError && !MinTriangleCount;
        }
    };

    namespace MeshImport
    {
        inline constexpr u32 kSidecarVersion = 1;

        // "<model>.<ext>.oloimport".
        [[nodiscard]] std::string SidecarPathFor(std::string_view modelPath);

        // True only when a sidecar exists AND parses. A missing one returns false with `out`
        // empty and logs nothing; a malformed one returns false and logs the reason.
        [[nodiscard]] bool LoadForModel(std::string_view modelPath, MeshImportSettings& out);

        [[nodiscard]] bool Parse(std::string_view yaml, MeshImportSettings& out);
        [[nodiscard]] std::string Emit(const MeshImportSettings& settings);
    } // namespace MeshImport
} // namespace OloEngine
