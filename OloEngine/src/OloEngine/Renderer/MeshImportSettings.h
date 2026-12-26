#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <optional>
#include <span>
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
//       SoakingMaterials: [Snow]  # the model's materials that soak up rain and stay matte (#2266)
//       StonyMaterials: [Gravel]  # those that shine a little in rain, like bare rock
//
// Every field but Version is optional; an omitted one keeps the process-wide value
// (ModelImporter::GetAutoLODConfig). MeshSourceSerializer reads the sidecar when it imports the
// model and keeps it on the MeshSource (MeshSource::GetImportSettings), which the asset pack
// carries, so ModelImporter::EnsureAutoLODGroup builds the same chain in the editor and in a
// packaged game, and AssetValidation measures that chain. The last two become a flag of those
// materials at import (MaterialFlag::SoaksRain, StonyInRain), and they carry it from there. A sidecar that does not parse is an
// error logged with its path, and the model imports with the process-wide settings.
namespace OloEngine
{
    namespace MeshOptimization
    {
        struct AutoLODSettings;
    }

    class Material;

    struct MeshImportSettings
    {
        std::optional<bool> AutoLODEnabled;
        std::optional<bool> PruneIslands;
        std::optional<f32> MaxStepError;
        std::optional<u32> MinTriangleCount;
        TArray<FString> SoakingMaterials;
        TArray<FString> StonyMaterials;

        // Overwrite the fields this sidecar sets.
        void ApplyTo(MeshOptimization::AutoLODSettings& settings) const;

        // Marks SoakingMaterials and StonyMaterials among a model's materials. A name none of them has is an error in the
        // log, and returns false; the others are marked all the same.
        bool MarkWetSurfaces(std::span<const Ref<Material>> materials) const;

        [[nodiscard]] bool IsEmpty() const
        {
            return !AutoLODEnabled && !PruneIslands && !MaxStepError && !MinTriangleCount && SoakingMaterials.IsEmpty() && StonyMaterials.IsEmpty();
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
