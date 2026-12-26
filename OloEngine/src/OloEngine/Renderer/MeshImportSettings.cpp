#include "OloEnginePCH.h"
#include "OloEngine/Renderer/MeshImportSettings.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshOptimization.h"

#include <yaml-cpp/yaml.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace OloEngine
{
    void MeshImportSettings::ApplyTo(MeshOptimization::AutoLODSettings& settings) const
    {
        if (PruneIslands)
            settings.PruneIslands = *PruneIslands;
        if (MaxStepError)
            settings.MaxStepError = *MaxStepError;
        if (MinTriangleCount)
            settings.MinTriangleCount = *MinTriangleCount;
    }

    bool MeshImportSettings::MarkWetSurfaces(std::span<const Ref<Material>> materials) const
    {
        const auto mark = [&materials](const TArray<FString>& names, const char* field, MaterialFlag flag)
        {
            bool allFound = true;
            for (const FString& name : names)
            {
                bool found = false;
                for (Ref<Material> material : materials)
                {
                    if (material && material->GetName() == name)
                    {
                        material->SetFlag(flag, true);
                        found = true;
                    }
                }
                if (!found)
                    OLO_CORE_ERROR("MeshImportSettings - '{}' names '{}', which the model does not have", field, name.ToStdString());
                allFound &= found;
            }
            return allFound;
        };
        const bool soaking = mark(SoakingMaterials, "SoakingMaterials", MaterialFlag::SoaksRain);
        const bool stony = mark(StonyMaterials, "StonyMaterials", MaterialFlag::StonyInRain);
        return soaking && stony;
    }

    namespace MeshImport
    {
        std::string SidecarPathFor(std::string_view modelPath)
        {
            return std::string(modelPath) + ".oloimport";
        }

        bool Parse(std::string_view yaml, MeshImportSettings& out)
        {
            out = MeshImportSettings{};
            try
            {
                const YAML::Node node = YAML::Load(std::string(yaml))["MeshImportSettings"];
                if (!node || !node.IsMap())
                {
                    OLO_CORE_ERROR("MeshImport::Parse - missing 'MeshImportSettings' map");
                    return false;
                }
                const YAML::Node version = node["Version"];
                if (!version || version.as<u32>(0u) != kSidecarVersion)
                {
                    OLO_CORE_ERROR("MeshImport::Parse - 'Version: {}' is required under 'MeshImportSettings'", kSidecarVersion);
                    return false;
                }
                for (const auto& field : node)
                {
                    const std::string key = field.first.as<std::string>();
                    if (key != "Version" && key != "AutoLOD" && key != "SoakingMaterials" && key != "StonyMaterials")
                    {
                        OLO_CORE_ERROR("MeshImport::Parse - unknown field '{}'", key);
                        return false;
                    }
                }
                if (const YAML::Node lod = node["AutoLOD"]; lod)
                {
                    if (!lod.IsMap())
                    {
                        OLO_CORE_ERROR("MeshImport::Parse - 'AutoLOD' must be a map");
                        return false;
                    }
                    for (const auto& field : lod)
                    {
                        const std::string key = field.first.as<std::string>();
                        if (key == "Enabled")
                            out.AutoLODEnabled = field.second.as<bool>();
                        else if (key == "PruneIslands")
                            out.PruneIslands = field.second.as<bool>();
                        else if (key == "MaxStepError")
                        {
                            const f32 value = field.second.as<f32>();
                            if (!std::isfinite(value) || value <= 0.0f)
                            {
                                OLO_CORE_ERROR("MeshImport::Parse - 'MaxStepError' must be finite and positive");
                                return false;
                            }
                            out.MaxStepError = value;
                        }
                        else if (key == "MinTriangleCount")
                            out.MinTriangleCount = field.second.as<u32>();
                        else
                        {
                            OLO_CORE_ERROR("MeshImport::Parse - unknown AutoLOD field '{}'", key);
                            return false;
                        }
                    }
                }
                for (const auto& [key, names] : { std::pair{ "SoakingMaterials", &out.SoakingMaterials }, std::pair{ "StonyMaterials", &out.StonyMaterials } })
                {
                    const YAML::Node list = node[key];
                    if (!list)
                        continue;
                    if (!list.IsSequence())
                    {
                        OLO_CORE_ERROR("MeshImport::Parse - '{}' must be a list of material names", key);
                        return false;
                    }
                    for (const auto& name : list)
                        names->Add(FString(name.as<std::string>()));
                }
                return true;
            }
            catch (const YAML::Exception& error)
            {
                OLO_CORE_ERROR("MeshImport::Parse - {}", error.what());
                out = MeshImportSettings{};
                return false;
            }
        }

        std::string Emit(const MeshImportSettings& settings)
        {
            YAML::Emitter emitter;
            emitter << YAML::BeginMap << YAML::Key << "MeshImportSettings" << YAML::Value << YAML::BeginMap;
            emitter << YAML::Key << "Version" << YAML::Value << kSidecarVersion;
            const bool anyLod = settings.AutoLODEnabled || settings.PruneIslands || settings.MaxStepError || settings.MinTriangleCount;
            if (anyLod)
            {
                emitter << YAML::Key << "AutoLOD" << YAML::Value << YAML::BeginMap;
                if (settings.AutoLODEnabled)
                    emitter << YAML::Key << "Enabled" << YAML::Value << *settings.AutoLODEnabled;
                if (settings.PruneIslands)
                    emitter << YAML::Key << "PruneIslands" << YAML::Value << *settings.PruneIslands;
                if (settings.MaxStepError)
                    emitter << YAML::Key << "MaxStepError" << YAML::Value << *settings.MaxStepError;
                if (settings.MinTriangleCount)
                    emitter << YAML::Key << "MinTriangleCount" << YAML::Value << *settings.MinTriangleCount;
                emitter << YAML::EndMap;
            }
            for (const auto& [key, names] : { std::pair{ "SoakingMaterials", &settings.SoakingMaterials }, std::pair{ "StonyMaterials", &settings.StonyMaterials } })
            {
                if (names->IsEmpty())
                    continue;
                emitter << YAML::Key << key << YAML::Value << YAML::Flow << YAML::BeginSeq;
                for (const FString& name : *names)
                    emitter << name.ToStdString();
                emitter << YAML::EndSeq;
            }
            emitter << YAML::EndMap << YAML::EndMap;
            return std::string(emitter.c_str()) + "\n";
        }

        bool LoadForModel(std::string_view modelPath, MeshImportSettings& out)
        {
            out = MeshImportSettings{};
            const std::filesystem::path sidecar(SidecarPathFor(modelPath));
            std::error_code ec;
            if (!std::filesystem::is_regular_file(sidecar, ec))
                return false;
            std::ifstream stream(sidecar);
            std::stringstream text;
            text << stream.rdbuf();
            if (!stream && !stream.eof())
            {
                OLO_CORE_ERROR("MeshImport::LoadForModel - cannot read {}", sidecar.string());
                return false;
            }
            if (!Parse(text.str(), out))
            {
                OLO_CORE_ERROR("MeshImport::LoadForModel - {} does not parse; the model imports with the default auto-LOD settings",
                               sidecar.string());
                return false;
            }
            return true;
        }
    } // namespace MeshImport
} // namespace OloEngine
