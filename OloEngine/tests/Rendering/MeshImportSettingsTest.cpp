// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "../TestTempDir.h"

#include "OloEngine/Renderer/MeshImportSettings.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/ModelTexturePath.h"

#include <filesystem>
#include <fstream>
#include <string>

// The saved import settings of a model file (#1930) and where a model's texture references may
// point. MeshImportSettings round-trips through its sidecar and refuses what it cannot read;
// ModelTexturePath accepts a shared library inside the project and refuses an escape.
namespace
{
    using namespace OloEngine;
    namespace fs = std::filesystem;

    TEST(MeshImportSettings, RoundTripsEveryField)
    {
        MeshImportSettings settings;
        settings.AutoLODEnabled = true;
        settings.PruneIslands = true;
        settings.MaxStepError = 0.25f;
        settings.MinTriangleCount = 64;
        MeshImportSettings parsed;
        ASSERT_TRUE(MeshImport::Parse(MeshImport::Emit(settings), parsed)) << MeshImport::Emit(settings);
        EXPECT_EQ(parsed.AutoLODEnabled, settings.AutoLODEnabled);
        EXPECT_EQ(parsed.PruneIslands, settings.PruneIslands);
        ASSERT_TRUE(parsed.MaxStepError.has_value());
        EXPECT_FLOAT_EQ(*parsed.MaxStepError, 0.25f);
        EXPECT_EQ(parsed.MinTriangleCount, settings.MinTriangleCount);
    }

    TEST(MeshImportSettings, AnOmittedFieldKeepsTheProcessWideValue)
    {
        MeshImportSettings parsed;
        ASSERT_TRUE(MeshImport::Parse("MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: true\n", parsed));
        MeshOptimization::AutoLODSettings settings;
        settings.MaxStepError = 0.3f;
        parsed.ApplyTo(settings);
        EXPECT_TRUE(settings.PruneIslands);
        EXPECT_FLOAT_EQ(settings.MaxStepError, 0.3f);
        EXPECT_EQ(settings.MinTriangleCount, MeshOptimization::AutoLODSettings{}.MinTriangleCount);
    }

    TEST(MeshImportSettings, RefusesWhatItCannotRead)
    {
        MeshImportSettings parsed;
        EXPECT_FALSE(MeshImport::Parse("MeshImportSettings:\n  AutoLOD:\n    PruneIslands: true\n", parsed)) << "no Version";
        EXPECT_FALSE(MeshImport::Parse("MeshImportSettings:\n  Version: 2\n", parsed)) << "a future Version";
        EXPECT_FALSE(MeshImport::Parse("MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    Prune: true\n", parsed)) << "a misspelt field";
        EXPECT_FALSE(MeshImport::Parse("MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    MaxStepError: .nan\n", parsed)) << "a NaN";
        EXPECT_FALSE(MeshImport::Parse("TextureImportSettings:\n  Version: 2\n", parsed)) << "a texture's sidecar";
    }

    TEST(MeshImportSettings, LoadsTheSidecarBesideTheModel)
    {
        const fs::path model = OloEngine::Tests::TempFile("Hut.gltf");
        MeshImportSettings loaded;
        EXPECT_FALSE(MeshImport::LoadForModel(model.generic_string(), loaded)) << "no sidecar yet";
        std::ofstream(MeshImport::SidecarPathFor(model.generic_string())) << "MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: true\n";
        ASSERT_TRUE(MeshImport::LoadForModel(model.generic_string(), loaded));
        EXPECT_EQ(loaded.PruneIslands, std::optional<bool>(true));
    }

    TEST(ModelTexturePath, AcceptsALibraryInsideTheProjectAndRefusesAnEscape)
    {
        const fs::path root = fs::weakly_canonical(OloEngine::Tests::TempDir("paths") / "Project" / "Assets");
        const fs::path model = root / "Models" / "Buildings" / "Hut";
        std::string reason;
        const auto library = ModelTexturePath::Resolve(model, "../../../Materials/Library/SnowColor.png", root, reason);
        ASSERT_TRUE(library.has_value()) << reason;
        EXPECT_EQ(library->generic_string(), (root / "Materials" / "Library" / "SnowColor.png").generic_string());

        EXPECT_TRUE(ModelTexturePath::Resolve(model, "HutColor.png", root, reason).has_value());
        EXPECT_FALSE(ModelTexturePath::Resolve(model, "../../../../Secrets/key.png", root, reason).has_value()) << "out of the project";
        EXPECT_FALSE(ModelTexturePath::Resolve(model, "../../../../AssetsX/x.png", root, reason).has_value()) << "a sibling sharing the prefix";
        EXPECT_FALSE(ModelTexturePath::Resolve(model, (root / "x.png").generic_string(), root, reason).has_value()) << "absolute";
    }

    TEST(ModelTexturePath, AModelOutsideTheProjectKeepsItsOwnFolder)
    {
        // An engine model (OloEditor/assets/...) opened while a project is active, and any model
        // with no project: its own folder is still a valid root, as before #1930.
        const fs::path base = fs::weakly_canonical(OloEngine::Tests::TempDir("paths"));
        const fs::path project = base / "Project" / "Assets";
        const fs::path model = base / "Engine" / "models" / "Fox";
        std::string reason;
        EXPECT_TRUE(ModelTexturePath::Resolve(model, "Texture.png", project, reason).has_value()) << reason;
        EXPECT_TRUE(ModelTexturePath::Resolve(model, "Textures/a.png", fs::path(), reason).has_value()) << reason;
        EXPECT_FALSE(ModelTexturePath::Resolve(model, "../a.png", fs::path(), reason).has_value());
        EXPECT_FALSE(ModelTexturePath::Resolve(model, "Textures/../../a.png", project, reason).has_value()) << "an escape hidden mid-path";
        // Opened by bare file name ("cube.obj"): the model's folder is the working directory.
        const auto bare = ModelTexturePath::Resolve(fs::path(), "cube.png", fs::path(), reason);
        EXPECT_TRUE(bare.has_value()) << reason;
    }
} // namespace
