#pragma once

#include "OloEngine/Project/Project.h"

#include <yaml-cpp/yaml.h>

#include <filesystem>

namespace YAML
{
    class Emitter;
    class Node;
} // namespace YAML

namespace OloEngine
{
    struct QualityTieringSettings;

    // The project's QualityTiering block. Shared with the shipped game's
    // manifest, so the runtime overlays the same tier the editor does (#1563).
    void SerializeQualityTiering(YAML::Emitter& out, const QualityTieringSettings& tiering);
    void DeserializeQualityTiering(const YAML::Node& node, QualityTieringSettings& tiering);

    class ProjectSerializer
    {
      public:
        ProjectSerializer(Ref<Project> project);

        bool Serialize(const std::filesystem::path& filepath);
        // Reads and validates the project into its config. False for a missing or
        // malformed file. Changes nothing outside the project: the process-wide
        // physics settings and layers are applied by ApplyPhysicsSettings, which
        // the caller runs only once it has decided to open the project (it can
        // still refuse it, for a native game module this binary lacks).
        bool Deserialize(const std::filesystem::path& filepath);

        // Applies the physics block of the file the last successful Deserialize
        // read to the process-wide physics settings and layers. Starts from the
        // engine defaults: a missing block, or one that is not a map, applies the
        // default settings and no layers (a fresh process's state); a field the
        // block leaves out, or gives an out-of-range value, takes its default; a
        // block without Layers leaves no layers. A Layers value that is not a
        // sequence, or a block with no recognised field, applies the default
        // settings and no layers. Every fallback is logged.
        void ApplyPhysicsSettings();

      private:
        Ref<Project> m_Project;
        YAML::Node m_PhysicsNode;
        std::filesystem::path m_SourcePath;
    };

} // namespace OloEngine
