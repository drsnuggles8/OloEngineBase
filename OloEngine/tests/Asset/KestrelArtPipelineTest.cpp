// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "../TestTempDir.h"

#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/Validation/AssetValidation.h"

#include <nlohmann/json.hpp>
#include <stb_image/stb_image_write.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

// KESTREL's art pipeline (#1930): every *.oloassetspec under KestrelProject/Assets passes the
// engine's validator against Tools/ArtPipeline/ArtPipeline.yaml, and the validator rejects a
// deliberately broken copy of each pilot asset (ropeway, hut, skier) for each kind of breakage
// the issue names: wrong scale, missing licence, over budget. The validator imports through the
// engine's importer, whose mesh cache is keyed by path; every case validates a staged copy of
// the project in its own temp directory, so concurrent ctest entries never share a cache entry.
// See docs/guides/kestrel-art-pipeline.md.
namespace
{
    namespace fs = std::filesystem;
    using namespace OloEngine;
    using namespace OloEngine::AssetValidation;

    fs::path ProjectDir()
    {
        return fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject";
    }

    // The parts of Assets/ a spec can reference: models, the material library and the register.
    fs::path StageProject(std::string_view label)
    {
        const fs::path project = OloEngine::Tests::TempDir(label) / "KestrelProject";
        for (const char* sub : { "Models", "Materials", "Credits" })
        {
            fs::create_directories(project / "Assets" / sub);
            fs::copy(ProjectDir() / "Assets" / sub, project / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        }
        fs::create_directories(project / "Tools" / "ArtPipeline");
        fs::copy_file(ProjectDir() / "Tools" / "ArtPipeline" / "ArtPipeline.yaml", project / "Tools" / "ArtPipeline" / "ArtPipeline.yaml",
                      fs::copy_options::overwrite_existing);
        return project;
    }

    PipelineConfig Config(const fs::path& project)
    {
        return LoadPipelineConfig(project / "Tools" / "ArtPipeline" / "ArtPipeline.yaml", project);
    }

    std::vector<std::string> CommittedSpecs()
    {
        std::vector<std::string> out;
        const fs::path assets = ProjectDir() / "Assets";
        for (const FString& spec : FindAssetSpecs(assets))
            out.push_back(fs::relative(fs::path(spec.ToStdString()), assets).generic_string());
        return out;
    }

    std::string CaseName(const ::testing::TestParamInfo<std::string>& info)
    {
        std::string name = fs::path(info.param).replace_extension().generic_string();
        for (char& c : name)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)))
                c = '_';
        }
        return name;
    }

    class KestrelArtSpec : public ::testing::TestWithParam<std::string>
    {
    };

    TEST_P(KestrelArtSpec, PassesValidation)
    {
        const fs::path project = StageProject("project");
        const Report report = ValidateFile(project / "Assets" / GetParam(), Config(project));
        std::cout << report.Describe().ToView();
        EXPECT_TRUE(report.Passed()) << report.Describe().ToView();
    }

    INSTANTIATE_TEST_SUITE_P(KestrelArtPipeline, KestrelArtSpec, ::testing::ValuesIn(CommittedSpecs()), CaseName);

    TEST(KestrelArtPipeline, EveryPilotAssetHasASpec)
    {
        const std::vector<std::string> specs = CommittedSpecs();
        for (const char* pilot : { "Models/Lifts/SingleChair/SingleChair.oloassetspec", "Models/Buildings/Hut/Hut.oloassetspec",
                                   "Models/Skier/Skier.oloassetspec" })
            EXPECT_NE(std::ranges::find(specs, pilot), specs.end()) << pilot << " is a #1930 pilot asset and needs a spec";
    }

    // Every building the build mode offers draws its validated model: Buildings.olocontent's Mesh
    // handle resolves in KESTREL's registry to a spec part whose Size is the definition's Size,
    // so the placement checks and the drawn building agree.
    TEST(KestrelArtPipeline, EveryBuildingDefinitionNamesAValidatedModelOfItsSize)
    {
        AssetRegistry registry;
        ASSERT_TRUE(registry.Deserialize(ProjectDir() / "AssetRegistry.oar"));
        const YAML::Node content = YAML::LoadFile((ProjectDir() / "Assets" / "Content" / "Buildings.olocontent").string());
        sizet buildings = 0;
        for (const YAML::Node& definition : content["Definitions"])
        {
            if (definition["Type"].as<std::string>() != "Building")
                continue;
            ++buildings;
            const std::string id = definition["Id"].as<std::string>();
            SCOPED_TRACE(id);
            ASSERT_TRUE(definition["Mesh"]) << "the build mode would draw a tinted box";
            const u64 handle = std::stoull(definition["Mesh"].as<std::string>());
            const AssetMetadata metadata = registry.GetMetadata(AssetHandle(handle));
            ASSERT_TRUE(metadata.IsValid()) << "Mesh " << handle << " is not in AssetRegistry.oar";
            const fs::path model = ProjectDir() / metadata.FilePath;
            ASSERT_EQ(model.extension(), ".gltf") << metadata.FilePath.generic_string();
            bool found = false;
            for (const fs::path& spec : fs::directory_iterator(model.parent_path()))
            {
                if (spec.extension() != ".oloassetspec")
                    continue;
                for (const PartSpec& part : LoadAssetSpec(spec).Parts)
                {
                    if (fs::path(part.Mesh.ToStdString()).filename() != model.filename())
                        continue;
                    found = true;
                    EXPECT_EQ(part.Kind.ToView(), "Building");
                    for (int axis = 0; axis < 3; ++axis)
                        EXPECT_NEAR(part.Size[axis], definition["Size"][axis].as<f32>(), 1e-4f) << "axis " << axis;
                }
            }
            EXPECT_TRUE(found) << model.generic_string() << " has no spec part";
        }
        EXPECT_GE(buildings, 6u);
    }

    // --- negative controls -------------------------------------------------------------------

    struct Pilot
    {
        const char* Name;
        const char* Spec;  // relative to Assets/
        const char* Gltf;  // a glTF of the spec's first part, relative to Assets/
        const char* Entry; // the register entry that covers it
    };

    const Pilot kPilots[] = {
        { "Ropeway", "Models/Lifts/SingleChair/SingleChair.oloassetspec", "Models/Lifts/SingleChair/SingleChairTower.gltf", "Models/" },
        { "Hut", "Models/Buildings/Hut/Hut.oloassetspec", "Models/Buildings/Hut/Hut.gltf", "Models/" },
        { "Skier", "Models/Skier/Skier.oloassetspec", "Models/Skier/LodenLOD0.gltf", "Models/" },
    };

    nlohmann::json ReadJson(const fs::path& path)
    {
        std::ifstream in(path);
        return nlohmann::json::parse(in);
    }

    void WriteJson(const fs::path& path, const nlohmann::json& doc)
    {
        std::ofstream(path) << doc.dump(1);
    }

    // True when a FAIL line of the report contains `needle`.
    bool Fails(const Report& report, std::string_view needle)
    {
        const std::string text = report.Describe().ToStdString();
        sizet start = 0;
        while (start < text.size())
        {
            const sizet end = std::min(text.find('\n', start), text.size());
            const std::string_view line(text.data() + start, end - start);
            if (line.find("FAIL ") != std::string_view::npos && line.find(needle) != std::string_view::npos)
                return true;
            start = end + 1;
        }
        return false;
    }

    class KestrelArtNegativeControl : public ::testing::TestWithParam<Pilot>
    {
    };

    TEST_P(KestrelArtNegativeControl, CleanCopyPasses)
    {
        const fs::path project = StageProject("clean");
        const Report report = ValidateFile(project / "Assets" / GetParam().Spec, Config(project));
        EXPECT_TRUE(report.Passed()) << report.Describe().ToView();
    }

    TEST_P(KestrelArtNegativeControl, RejectsWrongScale)
    {
        // A centimetre export: the root nodes scale the asset by 100.
        const fs::path project = StageProject("scale");
        const fs::path gltf = project / "Assets" / GetParam().Gltf;
        nlohmann::json doc = ReadJson(gltf);
        for (const auto& root : doc["scenes"][doc.value("scene", 0)]["nodes"])
            doc["nodes"][root.get<int>()]["scale"] = { 100.0, 100.0, 100.0 };
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / GetParam().Spec, Config(project));
        EXPECT_FALSE(report.Passed()) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "apply the scale before export")) << report.Describe().ToView();
        // A static mesh's geometry is measured with the node applied, so it is also too tall;
        // a skinned one is measured in its bind pose, so only the node check sees it.
        if (std::string_view(GetParam().Name) != "Skier")
            EXPECT_TRUE(Fails(report, "tall, outside")) << report.Describe().ToView();
    }

    TEST_P(KestrelArtNegativeControl, RejectsMissingLicence)
    {
        const fs::path project = StageProject("licence");
        const fs::path registerFile = project / "Assets" / "Credits" / "Credits.yaml";
        YAML::Node root = YAML::LoadFile(registerFile.string());
        YAML::Node kept(YAML::NodeType::Sequence);
        for (const YAML::Node& entry : root["Assets"])
        {
            if (entry["Path"].as<std::string>() != GetParam().Entry)
                kept.push_back(entry);
        }
        root["Assets"] = kept;
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(project / "Assets" / GetParam().Spec, Config(project));
        EXPECT_FALSE(report.Passed()) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "has no licence register entry")) << report.Describe().ToView();
    }

    TEST_P(KestrelArtNegativeControl, RejectsOverBudgetTexture)
    {
        // A 2048 x 2048 colour map with saved import settings: over every kind's size budget.
        const fs::path project = StageProject("texture");
        const fs::path gltf = project / "Assets" / GetParam().Gltf;
        const fs::path image = gltf.parent_path() / "Oversized.png";
        std::vector<unsigned char> pixels(static_cast<sizet>(2048) * 2048 * 3, 128);
        ASSERT_NE(stbi_write_png(image.string().c_str(), 2048, 2048, 3, pixels.data(), 2048 * 3), 0);
        std::ofstream(image.string() + ".oloimport") << "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n";
        nlohmann::json doc = ReadJson(gltf);
        if (!doc.contains("images"))
            doc["images"] = nlohmann::json::array();
        if (!doc.contains("textures"))
            doc["textures"] = nlohmann::json::array();
        doc["images"].push_back({ { "uri", "Oversized.png" } });
        doc["textures"].push_back({ { "source", doc["images"].size() - 1 } });
        doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = { { "index", doc["textures"].size() - 1 } };
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / GetParam().Spec, Config(project));
        EXPECT_FALSE(report.Passed()) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "Oversized.png is 2048x2048, over the")) << report.Describe().ToView();
    }

    INSTANTIATE_TEST_SUITE_P(KestrelArtPipeline, KestrelArtNegativeControl, ::testing::ValuesIn(kPilots),
                             [](const ::testing::TestParamInfo<Pilot>& info)
                             { return std::string(info.param.Name); });

    TEST(KestrelArtPipeline, RejectsOverBudgetTriangles)
    {
        // Sixty copies of the tower in one glTF: the same bounds, sixty times the triangles.
        const fs::path project = StageProject("triangles");
        const fs::path gltf = project / "Assets" / kPilots[0].Gltf;
        nlohmann::json doc = ReadJson(gltf);
        auto& roots = doc["scenes"][doc.value("scene", 0)]["nodes"];
        const nlohmann::json first = doc["nodes"][roots[0].get<int>()];
        for (int copy = 0; copy < 60; ++copy)
        {
            doc["nodes"].push_back(first);
            roots.push_back(doc["nodes"].size() - 1);
        }
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed()) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "triangles at LOD 0, over the LiftTower budget")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAZUpExport)
    {
        // Rotating the root -90 degrees about X lays the tower down: its height is now its depth.
        const fs::path project = StageProject("zup");
        const fs::path gltf = project / "Assets" / kPilots[0].Gltf;
        nlohmann::json doc = ReadJson(gltf);
        for (const auto& root : doc["scenes"][doc.value("scene", 0)]["nodes"])
            doc["nodes"][root.get<int>()]["rotation"] = { -0.70710678, 0.0, 0.0, 0.70710678 };
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed()) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "the spec declares")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsALicenceOffTheAllowlist)
    {
        const fs::path project = StageProject("allowlist");
        const fs::path registerFile = project / "Assets" / "Credits" / "Credits.yaml";
        YAML::Node root = YAML::LoadFile(registerFile.string());
        for (YAML::Node entry : root["Assets"])
        {
            if (entry["Path"].as<std::string>() == "Models/")
                entry["Licence"] = "CC-BY-NC-4.0";
        }
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "which is not on the allowlist")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAMapWithoutSavedImportSettings)
    {
        const fs::path project = StageProject("sidecar");
        fs::remove(project / "Assets" / "Materials" / "Library" / "PaintedSteelColor.png.oloimport");
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "has no saved import settings")) << report.Describe().ToView();
    }

    // --- the LOD deviation measure ------------------------------------------------------------

    TEST(KestrelArtPipeline, SurfaceDeviationMeasuresTheGapBetweenTwoSurfaces)
    {
        // A unit square and the same square lifted 0.25: every point is 0.25 from the other.
        const TArray<glm::vec3> square{ { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } };
        const TArray<glm::vec3> lifted{ { 0, 0.25f, 0 }, { 1, 0.25f, 0 }, { 1, 0.25f, 1 }, { 0, 0.25f, 1 } };
        const TArray<u32> quad{ 0, 1, 2, 0, 2, 3 };
        EXPECT_NEAR(SurfaceDeviation(square, quad, square, quad), 0.0f, 1e-6f);
        EXPECT_NEAR(SurfaceDeviation(square, quad, lifted, quad), 0.25f, 1e-5f);
        // Dropping half the square: the dropped triangle's centroid, (1/3, 0, 2/3), lies
        // 1/3 * sqrt(2) / 2 = 0.2357 from the kept triangle's diagonal edge.
        const TArray<u32> half{ 0, 1, 2 };
        EXPECT_NEAR(SurfaceDeviation(square, quad, square, half), 0.2357f, 1e-3f);
    }
} // namespace
