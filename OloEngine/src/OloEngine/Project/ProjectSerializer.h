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
        // engine defaults. A missing block applies the default settings and no
        // layers (a fresh process's state) without a log line: it is how a project
        // that sets nothing looks. A field the block leaves out takes its default;
        // a numeric field out of its range is clamped into it, a non-finite one
        // takes its default (ValidatePhysicsSettings, logged);
        // an invalid CaptureMethod keeps its default (logged). A block without
        // Layers leaves no layers. A block that is not a map, a Layers value that
        // is not a sequence, or a block with no recognised field applies the
        // default settings and no layers (logged).
        void ApplyPhysicsSettings();

      private:
        Ref<Project> m_Project;
        YAML::Node m_PhysicsNode;
        std::filesystem::path m_SourcePath;
    };

} // namespace OloEngine
