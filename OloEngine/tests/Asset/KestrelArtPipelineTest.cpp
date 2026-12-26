// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "../TestTempDir.h"

#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/Interchange/MeshImporterRegistry.h"
#include "OloEngine/Asset/Validation/AssetValidation.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "TestPaths.h"

#include <nlohmann/json.hpp>
#include <stb_image/stb_image.h>
#include <stb_image/stb_image_write.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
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
        const fs::path dir = OloEngine::Tests::TempDir(label);
        OloEngine::Tests::RemoveAtTestEnd(dir); // about 0.4 GB a copy, and there are about a hundred cases
        const fs::path project = dir / "KestrelProject";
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

    // The engine takes the occlusion off all light from the sky; Blender ignores it. A map whose open surface is not 1 makes a wall
    // or a snow field dull in the game and in no render before it.
    TEST(KestrelArtPipeline, TheOpenSurfaceOfASharedMapSeesTheWholeSky)
    {
        u32 maps = 0;
        for (const auto& entry : fs::directory_iterator(ProjectDir() / "Assets" / "Materials" / "Library"))
        {
            const std::string name = entry.path().filename().string();
            if (!name.ends_with("ORM.png"))
                continue;
            i32 width = 0;
            i32 height = 0;
            i32 channels = 0;
            stbi_uc* pixels = stbi_load(entry.path().string().c_str(), &width, &height, &channels, 3);
            ASSERT_NE(pixels, nullptr) << name;
            // A trim sheet is a stack of strips, so a dull one hides behind the others in a look at the whole map: painted
            // boards at 0.78 passed until #2215. The thinnest strip is a sixteenth of the sheet.
            constexpr i32 kParts = 16;
            for (i32 part = 0; part < kParts; ++part)
            {
                const i32 from = part * height / kParts, to = (part + 1) * height / kParts;
                sizet open = 0;
                for (i32 i = from * width; i < to * width; ++i)
                    open += pixels[static_cast<sizet>(i) * 3] >= 242 ? 1 : 0; // 0.95
                EXPECT_GE(static_cast<f64>(open) / static_cast<f64>((to - from) * width), 0.05)
                    << name << ", rows " << from << " to " << to << ": no part of it sees 95 % of the sky";
            }
            stbi_image_free(pixels);
            ++maps;
        }
        EXPECT_GE(maps, 18u);
    }

    TEST(KestrelArtPipeline, TheMaterialLibraryFitsItsBudget)
    {
        const fs::path project = StageProject("library");
        const LibraryReport report = ValidateLibrary(Config(project));
        std::cout << report.Describe().ToView();
        EXPECT_TRUE(report.Passed()) << report.Describe().ToView();
        EXPECT_GT(report.TextureCount, 0u);
    }

    TEST(KestrelArtPipeline, EveryPilotAssetHasASpec)
    {
        const std::vector<std::string> specs = CommittedSpecs();
        for (const char* pilot : { "Models/Lifts/SingleChair/SingleChair.oloassetspec", "Models/Buildings/Hut/Hut.oloassetspec",
                                   "Models/Skier/Skier.oloassetspec" })
            EXPECT_NE(std::ranges::find(specs, pilot), specs.end()) << pilot << " is a #1930 pilot asset and needs a spec";
    }

    // A triangle without texture area has no gradient, so its normal map is dropped (#2147: tubes
    // with an odd number of sides lost a strip each, 670 triangles on the ski rack). Slivers of
    // the snow surfaces stay under one in a thousand.
    TEST(KestrelArtPipeline, GeneratedPartsKeepTextureAreaOnTheirTriangles)
    {
        const fs::path project = StageProject("texture-area");
        sizet parts = 0;
        for (const std::string& spec : CommittedSpecs())
        {
            for (const PartSpec& part : LoadAssetSpec(project / "Assets" / spec).Parts)
            {
                if (part.Kind.ToView() == "Character")
                    continue; // painted with a colour swatch, #1748's
                SCOPED_TRACE(part.Mesh.ToStdString());
                const MeshImportResult result = MeshImporterRegistry::Get().Import(fs::path(part.Mesh.ToStdString()));
                ASSERT_TRUE(result.Succeeded()) << result.Error;
                const auto stats = MeshOptimization::AnalyzeDegenerateTriangles(*result.Source);
                ASSERT_GT(stats.TriangleCount, 0u);
                EXPECT_LE(stats.ZeroUvAreaCount * 1000, stats.TriangleCount) << stats.ZeroUvAreaCount << " of " << stats.TriangleCount;
                ++parts;
            }
        }
        EXPECT_GE(parts, 20u);
    }

    // The pictures of the trim sheets: signs, notices and window panes, by their cell in the sheet's 1024
    // layout units, whatever its maps' size (TRIMS in Tools/ArtPipeline/kestrel_scans.py).
    struct Picture
    {
        const char* Material;
        const char* Name;
        glm::vec2 Min;
        glm::vec2 Max;
    };
    constexpr Picture kPictures[] = {
        { "TrimJoinery", "glassLace", { 0, 640 }, { 192, 896 } },
        { "TrimJoinery", "glassCheck", { 192, 640 }, { 384, 896 } },
        { "TrimJoinery", "glassDark", { 384, 640 }, { 576, 896 } },
        { "TrimJoinery", "prices", { 576, 640 }, { 768, 896 } },
        { "TrimJoinery", "map", { 768, 640 }, { 1024, 896 } },
        { "TrimJoinery", "signTickets", { 0, 896 }, { 640, 1024 } },
        { "TrimJoinery", "signLift", { 640, 896 }, { 1024, 1024 } },
        { "TrimVillage", "clock", { 0, 480 }, { 192, 672 } },
        { "TrimVillage", "leaded", { 256, 480 }, { 384, 736 } },
        { "TrimWindow", "room0", { 0, 0 }, { 341, 400 } },
        { "TrimWindow", "room1", { 341, 0 }, { 682, 400 } },
        { "TrimWindow", "room2", { 682, 0 }, { 1023, 400 } },
        { "TrimWindow", "room3", { 0, 400 }, { 341, 800 } },
        { "TrimWindow", "room4", { 341, 400 }, { 682, 800 } },
        { "TrimWindow", "room5", { 682, 400 }, { 1023, 800 } },
        { "TrimWindow", "innName", { 0, 800 }, { 1024, 928 } },
        { "TrimVillage", "menu", { 384, 480 }, { 560, 736 } },
        { "TrimVillage", "courses", { 560, 480 }, { 736, 736 } },
        { "TrimVillage", "rescue", { 736, 480 }, { 880, 736 } },
        { "TrimVillage", "poster", { 880, 480 }, { 1024, 736 } },
        { "TrimVillage", "signRestaurant", { 0, 736 }, { 512, 832 } },
        { "TrimVillage", "signSkiSchool", { 512, 736 }, { 1024, 832 } },
        { "TrimVillage", "signFirstAid", { 0, 832 }, { 480, 928 } },
        { "TrimVillage", "signGasthof", { 480, 832 }, { 1024, 928 } },
        { "TrimVillage", "signKiosk", { 0, 928 }, { 240, 1024 } },
        { "TrimVillage", "signPump", { 240, 928 }, { 560, 1024 } },
        { "TrimVillage", "signMeeting", { 560, 928 }, { 928, 1024 } },
        { "TrimVillage", "signParking", { 928, 928 }, { 1024, 1024 } },
        { "TrimLift", "plate", { 0, 960 }, { 128, 1024 } },
        { "TrimLift", "danger", { 128, 960 }, { 256, 1024 } },
        { "TrimModern", "sesselbahn", { 0, 736 }, { 640, 864 } },
        { "TrimModern", "seats", { 640, 736 }, { 768, 864 } },
        { "TrimModern", "chairNumber", { 768, 736 }, { 896, 864 } },
        { "TrimModern", "console", { 896, 736 }, { 1024, 864 } },
        { "TrimModern", "wait", { 0, 864 }, { 224, 1024 } },
        { "TrimModern", "barShut", { 224, 864 }, { 480, 1024 } },
        { "TrimModern", "barOpen", { 480, 864 }, { 736, 1024 } },
        { "TrimModern", "tipsUp", { 736, 864 }, { 1024, 1024 } },
        { "TrimRopeway", "gondelbahn", { 0, 512 }, { 608, 624 } },
        { "TrimRopeway", "seilbahn", { 608, 512 }, { 1024, 624 } },
        { "TrimRopeway", "standseilbahn", { 0, 624 }, { 640, 736 } },
        { "TrimRopeway", "rodelbahn", { 640, 624 }, { 1024, 736 } },
        { "TrimRopeway", "vorzeigen", { 0, 736 }, { 384, 832 } },
        { "TrimRopeway", "kasse", { 384, 736 }, { 592, 832 } },
        { "TrimRopeway", "einstieg", { 592, 736 }, { 808, 832 } },
        { "TrimRopeway", "ausstieg", { 808, 736 }, { 1024, 832 } },
        { "TrimRopeway", "verboten", { 0, 832 }, { 384, 928 } },
        { "TrimRopeway", "persons4", { 384, 832 }, { 608, 928 } },
        { "TrimRopeway", "persons25", { 608, 832 }, { 832, 928 } },
        { "TrimRopeway", "cab7", { 832, 832 }, { 928, 928 } },
        { "TrimRopeway", "cab2", { 928, 832 }, { 1024, 928 } },
        { "TrimRopeway", "bread", { 0, 928 }, { 128, 1024 } },
        { "TrimRopeway", "sausage", { 128, 928 }, { 256, 1024 } },
        { "TrimRopeway", "dumpling", { 256, 928 }, { 384, 1024 } },
        { "TrimRopeway", "soup", { 384, 928 }, { 512, 1024 } },
        { "TrimRopeway", "strudel", { 512, 928 }, { 640, 1024 } },
        { "TrimRopeway", "beer", { 640, 928 }, { 768, 1024 } },
        { "TrimRopeway", "salad", { 768, 928 }, { 896, 1024 } },
        { "TrimRopeway", "schnitzel", { 896, 928 }, { 1024, 1024 } },
        { "TrimSigns", "schlepplift", { 0, 0 }, { 640, 128 } },
        { "TrimSigns", "seillift", { 640, 0 }, { 1024, 128 } },
        { "TrimSigns", "doppellift", { 0, 128 }, { 640, 256 } },
        { "TrimSigns", "loslassen", { 640, 128 }, { 1024, 256 } },
        { "TrimSigns", "arrowBlue", { 0, 256 }, { 448, 352 } },
        { "TrimSigns", "arrowRed", { 448, 256 }, { 896, 352 } },
        { "TrimSigns", "arrowBlack", { 0, 352 }, { 448, 448 } },
        { "TrimSigns", "arrowHut", { 448, 352 }, { 896, 448 } },
        { "TrimSigns", "arrowLift", { 0, 448 }, { 448, 544 } },
        { "TrimSigns", "arrowExit", { 448, 448 }, { 896, 544 } },
        { "TrimSigns", "levelLow", { 896, 256 }, { 1024, 320 } },
        { "TrimSigns", "levelMid", { 896, 320 }, { 1024, 384 } },
        { "TrimSigns", "levelHigh", { 896, 384 }, { 1024, 448 } },
        { "TrimSigns", "hydrant", { 896, 448 }, { 1024, 544 } },
        { "TrimSigns", "discBlue", { 0, 544 }, { 192, 736 } },
        { "TrimSigns", "discRed", { 192, 544 }, { 384, 736 } },
        { "TrimSigns", "discBlack", { 384, 544 }, { 576, 736 } },
        { "TrimSigns", "clock", { 576, 544 }, { 768, 736 } },
        { "TrimSigns", "avalanche", { 0, 736 }, { 288, 960 } },
        { "TrimSigns", "closed", { 288, 736 }, { 608, 960 } },
        { "TrimSigns", "queue", { 608, 736 }, { 832, 960 } },
        { "TrimSigns", "gauge", { 832, 736 }, { 1024, 960 } },
        { "TrimBoards", "arrowBlue", { 0, 320 }, { 512, 408 } },
        { "TrimBoards", "arrowRed", { 512, 320 }, { 1024, 408 } },
        { "TrimBoards", "arrowBlack", { 0, 408 }, { 512, 496 } },
        { "TrimBoards", "arrowPlain", { 512, 408 }, { 1024, 496 } },
        { "TrimBoards", "discBlue", { 0, 496 }, { 256, 752 } },
        { "TrimBoards", "discRed", { 256, 496 }, { 512, 752 } },
        { "TrimBoards", "discBlack", { 512, 496 }, { 768, 752 } },
        { "TrimMachine", "lamp", { 256, 864 }, { 416, 1024 } },
        { "TrimMachine", "dash", { 672, 864 }, { 896, 1024 } },
        { "TrimMachine", "tail", { 896, 864 }, { 1024, 1024 } },
    };

    struct PictureTriangle
    {
        u32 FirstIndex;
        glm::vec3 Normal;
        std::array<glm::vec3, 3> Corners;
    };

    std::vector<PictureTriangle> TrianglesOf(const MeshSource& mesh, const Picture& picture)
    {
        std::vector<PictureTriangle> out;
        const auto& vertices = mesh.GetVertices();
        const auto& indices = mesh.GetIndices();
        for (const Submesh& submesh : mesh.GetSubmeshes())
        {
            const auto material = mesh.GetImportedMaterialForSubmesh(static_cast<u32>(&submesh - mesh.GetSubmeshes().GetData()));
            if (!material || material->GetName().ToStdString().find(picture.Material) == std::string::npos)
                continue;
            for (u32 i = submesh.m_BaseIndex; i + 2 < submesh.m_BaseIndex + submesh.m_IndexCount; i += 3)
            {
                const Vertex& a = vertices[static_cast<i32>(indices[static_cast<i32>(i)])];
                const Vertex& b = vertices[static_cast<i32>(indices[static_cast<i32>(i + 1)])];
                const Vertex& c = vertices[static_cast<i32>(indices[static_cast<i32>(i + 2)])];
                // The importer flips V, and the cells count rows from the top.
                const glm::vec2 middle = (a.TexCoord + b.TexCoord + c.TexCoord) / 3.0f;
                const glm::vec2 uv = glm::vec2(middle.x, 1.0f - middle.y) * 1024.0f;
                if (glm::any(glm::lessThan(uv, picture.Min)) || glm::any(glm::greaterThan(uv, picture.Max)))
                    continue;
                out.push_back({ i, glm::normalize(glm::cross(b.Position - a.Position, c.Position - a.Position)), { a.Position, b.Position, c.Position } });
            }
        }
        return out;
    }

    // How far `surface` lies behind `front`, in metres, where it covers any part of it and faces the same
    // way; negative when it does not. The part of `front` in the layer just before the surface is cut to
    // the surface's outline, so a strip is found however narrow it is. In double precision: in single, the two halves of a
    // 3 m sign overlap by a square millimetre along their common edge.
    f32 DistanceBehind(const PictureTriangle& front, const std::array<glm::vec3, 3>& surface)
    {
        constexpr f64 kClose = 0.01;
        constexpr f64 kSame = 1.0e-5;    // rounding of a surface that touches the picture's plane
        constexpr f64 kMinArea = 1.0e-6; // 1 mm2: neighbours that share an edge overlap by rounding only
        const std::array<glm::dvec3, 3> back{ glm::dvec3(surface[0]), glm::dvec3(surface[1]), glm::dvec3(surface[2]) };
        const glm::dvec3 cross = glm::cross(back[1] - back[0], back[2] - back[0]);
        if (glm::length(cross) < 2.0 * kMinArea)
            return -1.0f;
        const glm::dvec3 normal = glm::normalize(cross);
        if (glm::dot(normal, glm::dvec3(front.Normal)) < 0.9)
            return -1.0f;

        std::vector<glm::dvec3> piece(front.Corners.begin(), front.Corners.end());
        // Keep the side of the plane where dot(direction, p) >= offset.
        const auto cut = [&piece](const glm::dvec3& direction, f64 offset)
        {
            std::vector<glm::dvec3> kept;
            for (sizet i = 0; i < piece.size(); ++i)
            {
                const glm::dvec3& a = piece[i];
                const glm::dvec3& b = piece[(i + 1) % piece.size()];
                const f64 da = glm::dot(direction, a) - offset;
                const f64 db = glm::dot(direction, b) - offset;
                if (da >= 0.0)
                    kept.push_back(a);
                if ((da >= 0.0) != (db >= 0.0))
                    kept.push_back(a + (b - a) * (da / (da - db)));
            }
            piece = std::move(kept);
        };
        const f64 plane = glm::dot(normal, back[0]);
        cut(normal, plane - kSame);
        cut(-normal, -(plane + kClose));
        for (sizet k = 0; k < 3; ++k)
        {
            const glm::dvec3 inward = glm::normalize(glm::cross(normal, back[(k + 1) % 3] - back[k]));
            cut(inward, glm::dot(inward, back[k]));
        }

        glm::dvec3 area{ 0.0 };
        for (sizet i = 2; i < piece.size(); ++i)
            area += glm::cross(piece[i - 1] - piece[0], piece[i] - piece[0]) * 0.5;
        if (glm::length(area) < kMinArea)
            return -1.0f;
        f64 nearest = kClose;
        for (const glm::dvec3& p : piece)
            nearest = std::min(nearest, glm::dot(normal, p) - plane);
        return static_cast<f32>(std::max(nearest, 0.0));
    }

    // A picture is the front of its board, not a sheet laid on it. Millimetres in front of the board
    // are less than the depth buffer tells apart 1,800 m from the world's origin: there the ticket
    // office's piste map vanished behind its own board on Vulkan (#2147).
    TEST(KestrelArtPipeline, PicturesHaveNoSurfaceCloseBehindThem)
    {
        const fs::path project = StageProject("pictures-behind");
        sizet checked = 0;
        for (const std::string& spec : CommittedSpecs())
        {
            for (const PartSpec& part : LoadAssetSpec(project / "Assets" / spec).Parts)
            {
                SCOPED_TRACE(part.Mesh.ToStdString());
                const MeshImportResult result = MeshImporterRegistry::Get().Import(fs::path(part.Mesh.ToStdString()));
                ASSERT_TRUE(result.Succeeded()) << result.Error;
                const auto& vertices = result.Source->GetVertices();
                const auto& indices = result.Source->GetIndices();
                for (const Picture& picture : kPictures)
                {
                    for (const PictureTriangle& front : TrianglesOf(*result.Source, picture))
                    {
                        ++checked;
                        const auto& c = front.Corners;
                        const glm::vec3 reach(0.02f);
                        const glm::vec3 low = glm::min(glm::min(c[0], c[1]), c[2]) - reach;
                        const glm::vec3 high = glm::max(glm::max(c[0], c[1]), c[2]) + reach;
                        for (const Submesh& submesh : result.Source->GetSubmeshes())
                        {
                            for (u32 i = submesh.m_BaseIndex; i + 2 < submesh.m_BaseIndex + submesh.m_IndexCount; i += 3)
                            {
                                if (i == front.FirstIndex)
                                    continue;
                                std::array<glm::vec3, 3> surface;
                                for (u32 k = 0; k < 3; ++k)
                                    surface[k] = vertices[static_cast<i32>(indices[static_cast<i32>(i + k)])].Position;
                                // Most surfaces of a building are nowhere near the picture.
                                if (glm::any(glm::lessThan(glm::max(glm::max(surface[0], surface[1]), surface[2]), low)) ||
                                    glm::any(glm::greaterThan(glm::min(glm::min(surface[0], surface[1]), surface[2]), high)))
                                    continue;
                                const f32 found = DistanceBehind(front, surface);
                                EXPECT_LT(found, 0.0f) << picture.Name << ": a surface " << found * 1000.0f << " mm behind it";
                            }
                        }
                    }
                }
            }
        }
        EXPECT_GE(checked, 40u) << "the trim cells no longer match TRIMS in kestrel_scans.py";
    }

    // The guard's own control: a strip of board along one edge of the 1.94 m KASSA sign, 40 mm wide and
    // then 4 mm, is found; the same strip beside the sign or well behind it is not.
    TEST(KestrelArtPipeline, ThePictureGuardFindsAThinStripAlongAnEdge)
    {
        constexpr f32 kWidth = 1.94f;
        constexpr f32 kHeight = 0.388f;
        const auto rectangle = [](f32 x0, f32 x1, f32 z)
        {
            const glm::vec3 a{ x0, 0.0f, z }, b{ x1, 0.0f, z }, c{ x1, kHeight, z }, d{ x0, kHeight, z };
            return std::array<std::array<glm::vec3, 3>, 2>{ { { a, b, c }, { a, c, d } } };
        };
        const auto found = [&rectangle](f32 x0, f32 x1, f32 z)
        {
            f32 nearest = -1.0f;
            for (const auto& corners : rectangle(0.0f, kWidth, 0.0f))
            {
                for (const auto& surface : rectangle(x0, x1, z))
                    nearest = std::max(nearest, DistanceBehind({ 0, { 0.0f, 0.0f, 1.0f }, corners }, surface));
            }
            return nearest;
        };
        for (const f32 strip : { 0.04f, 0.004f })
        {
            SCOPED_TRACE(strip);
            EXPECT_NEAR(found(0.0f, strip, -0.001f), 0.001f, 1.0e-5f) << "left edge";
            EXPECT_NEAR(found(kWidth - strip, kWidth, -0.001f), 0.001f, 1.0e-5f) << "right edge";
            EXPECT_GE(found(0.0f, strip, 0.0f), 0.0f) << "in the picture's own plane";
            EXPECT_LT(found(-strip, 0.0f, -0.001f), 0.0f) << "beside the sign";
            EXPECT_LT(found(-strip, 0.0f, 0.0f), 0.0f) << "a neighbour that shares the edge";
            EXPECT_LT(found(0.0f, strip, -0.02f), 0.0f) << "20 mm behind";
            EXPECT_LT(found(0.0f, strip, 0.001f), 0.0f) << "in front";
        }
    }

    // The contact sheets print the report's size, so a buried foundation must not count as height.
    TEST(KestrelArtPipeline, TheReportGivesTheHeightAboveTheGround)
    {
        const fs::path project = StageProject("report-height");
        const AssetSpec spec = LoadAssetSpec(project / "Assets" / "Models/Lifts/SingleChair/SingleChair.oloassetspec");
        const Report report = Validate(spec, Config(project));
        ASSERT_EQ(report.Parts.Num(), spec.Parts.Num());
        const PartReport& tower = report.Parts[0];
        ASSERT_EQ(tower.Kind.ToView(), "LiftTower");
        ASSERT_LT(tower.BoundsMin.y, -1.0f) << "the tower no longer has a foundation to leave out";
        EXPECT_NEAR(tower.Size.y, spec.Parts[0].Size.y, 0.05f);
        const std::string size = fmt::format("size {:.2f} x {:.2f} x {:.2f} m", tower.Size.x, tower.BoundsMax.y, tower.Size.z);
        EXPECT_NE(report.Describe().ToStdString().find(size), std::string::npos) << size << " not in " << report.Describe().ToView();
    }

    // Every building the build mode offers draws its validated model: Buildings.olocontent's Mesh
    // handle resolves in KESTREL's registry to a spec part whose Size is the definition's Size,
    // so the placement checks and the drawn building agree. Its SnowMesh, the same building with
    // snow on the roof (#2165), stands on the same footprint and may be a little taller.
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
            for (const char* const field : { "Mesh", "SnowMesh" })
            {
                SCOPED_TRACE(field);
                ASSERT_TRUE(definition[field]) << "the build mode would draw a tinted box, or a bare roof in the snow";
                const u64 handle = std::stoull(definition[field].as<std::string>());
                const AssetMetadata metadata = registry.GetMetadata(AssetHandle(handle));
                ASSERT_TRUE(metadata.IsValid()) << field << ' ' << handle << " is not in AssetRegistry.oar";
                const fs::path model = ProjectDir() / metadata.FilePath;
                ASSERT_EQ(model.extension(), ".gltf") << metadata.FilePath.generic_string();
                const bool snow = std::string_view(field) == "SnowMesh";
                EXPECT_EQ(model.stem().string().ends_with("Snow"), snow) << metadata.FilePath.generic_string();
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
                            EXPECT_NEAR(part.Size[axis], definition["Size"][axis].as<f32>(), snow && axis == 1 ? 0.5f : 1e-4f) << "axis " << axis;
                        // The ground rectangle placement reserves is the definition's footprint.
                        ASSERT_TRUE(part.HasFootprint);
                        const f32 halfX = definition["Size"][0].as<f32>() * 0.5f;
                        const f32 halfZ = definition["Size"][2].as<f32>() * 0.5f;
                        EXPECT_NEAR(part.Footprint.x, -halfX, 1e-4f);
                        EXPECT_NEAR(part.Footprint.y, -halfZ, 1e-4f);
                        EXPECT_NEAR(part.Footprint.z, halfX, 1e-4f);
                        EXPECT_NEAR(part.Footprint.w, halfZ, 1e-4f);
                    }
                }
                EXPECT_TRUE(found) << model.generic_string() << " has no spec part";
            }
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
        { "Ropeway", "Models/Lifts/SingleChair/SingleChair.oloassetspec", "Models/Lifts/SingleChair/SingleChairTower.gltf",
          "Models/Lifts/SingleChair/" },
        { "Hut", "Models/Buildings/Hut/Hut.oloassetspec", "Models/Buildings/Hut/Hut.gltf", "Models/Buildings/Hut/" },
        { "Skier", "Models/Skier/Skier.oloassetspec", "Models/Skier/LodenLOD0.gltf", "Models/Skier/" },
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

    std::string ReadText(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }

    void WriteText(const fs::path& path, const std::string& text)
    {
        std::ofstream(path, std::ios::binary) << text;
    }

    // Replace `from` with `to` in a staged file; the edit must apply.
    void Rewrite(const fs::path& path, std::string_view from, std::string_view to)
    {
        std::string text = ReadText(path);
        const sizet at = text.find(from);
        ASSERT_NE(at, std::string::npos) << from << " not in " << path.generic_string();
        text.replace(at, from.size(), to);
        WriteText(path, text);
    }

    // Edit one Kinds entry of the staged ArtPipeline.yaml.
    void EditKind(const fs::path& project, std::string_view kind, const char* key, const YAML::Node& value)
    {
        const fs::path file = project / "Tools" / "ArtPipeline" / "ArtPipeline.yaml";
        YAML::Node root = YAML::LoadFile(file.string());
        bool found = false;
        for (YAML::Node entry : root["ArtPipeline"]["Kinds"])
        {
            if (entry["Kind"].as<std::string>() == kind)
            {
                entry[key] = value;
                found = true;
            }
        }
        ASSERT_TRUE(found) << kind;
        std::ofstream(file) << YAML::Dump(root);
    }

    // The staged register, to edit and write back.
    fs::path RegisterFile(const fs::path& project)
    {
        return project / "Assets" / "Credits" / "Credits.yaml";
    }

    // Point the root nodes of a staged glTF's scene at `apply`.
    template<typename F>
    void EditRoots(const fs::path& gltf, F&& apply)
    {
        nlohmann::json doc = ReadJson(gltf);
        for (const auto& root : doc["scenes"][doc.value("scene", 0)]["nodes"])
            apply(doc["nodes"][root.get<int>()]);
        WriteJson(gltf, doc);
    }

    std::vector<unsigned char> PngBytes(int width, int height)
    {
        std::vector<unsigned char> pixels(static_cast<sizet>(width) * height * 3, 128);
        std::vector<unsigned char> out;
        stbi_write_png_to_func([](void* context, void* data, int size)
                               {
                                   auto* bytes = static_cast<std::vector<unsigned char>*>(context);
                                   bytes->insert(bytes->end(), static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + size); },
                               &out, width, height, 3, pixels.data(), width * 3);
        return out;
    }

    // True when a FAIL line of the report (a Report or a LibraryReport) contains `needle`.
    bool Fails(const auto& report, std::string_view needle)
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
        // A colour map 4096 pixels long, with saved import settings: over every kind's size budget.
        const fs::path project = StageProject("texture");
        const fs::path gltf = project / "Assets" / GetParam().Gltf;
        const fs::path image = gltf.parent_path() / "Oversized.png";
        std::vector<unsigned char> pixels(static_cast<sizet>(4096) * 64 * 3, 128);
        ASSERT_NE(stbi_write_png(image.string().c_str(), 4096, 64, 3, pixels.data(), 4096 * 3), 0);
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
        EXPECT_TRUE(Fails(report, "Oversized.png is 4096x64, over the")) << report.Describe().ToView();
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
        const fs::path registerFile = RegisterFile(project);
        YAML::Node root = YAML::LoadFile(registerFile.string());
        for (YAML::Node entry : root["Assets"])
        {
            if (entry["Path"].as<std::string>() == kPilots[0].Entry)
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
        fs::remove(project / "Assets" / "Materials" / "Library" / "TrimLiftColor.png.oloimport");
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "has no saved import settings")) << report.Describe().ToView();
    }

    // The allowlist rule itself: a licence that is listed but does not state Commercial: true
    // is not allowlisted. Deleting the Commercial filter turns this red.
    TEST(KestrelArtPipeline, RejectsALicenceThatIsNotCommercial)
    {
        const fs::path project = StageProject("commercial");
        const fs::path registerFile = RegisterFile(project);
        YAML::Node root = YAML::LoadFile(registerFile.string());
        for (YAML::Node licence : root["Licences"])
        {
            if (licence["Id"].as<std::string>() == "KESTREL-Proprietary")
                licence["Commercial"] = false;
        }
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "is under licence KESTREL-Proprietary, which is not on the allowlist")) << report.Describe().ToView();
    }

    // A non-commercial licence that claims Commercial: true stays off the allowlist, as in the
    // pre-commit hook.
    TEST(KestrelArtPipeline, RejectsANonCommercialLicenceThatClaimsCommercial)
    {
        const fs::path project = StageProject("noncommercial");
        const fs::path registerFile = RegisterFile(project);
        YAML::Node root = YAML::LoadFile(registerFile.string());
        YAML::Node licence;
        licence["Id"] = "CC-BY-NC-4.0";
        licence["Name"] = "Creative Commons Attribution-NonCommercial 4.0";
        licence["Url"] = "https://creativecommons.org/licenses/by-nc/4.0/";
        licence["Commercial"] = true;
        licence["Attribution"] = true;
        root["Licences"].push_back(licence);
        for (YAML::Node entry : root["Assets"])
        {
            if (entry["Path"].as<std::string>() == kPilots[0].Entry)
                entry["Licence"] = "CC-BY-NC-4.0";
        }
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "is under licence CC-BY-NC-4.0, which is not on the allowlist")) << report.Describe().ToView();
    }

    // A third-party model dropped into a new folder under Models/ is not vouched for by a
    // Models/ catch-all: it needs an entry of its own.
    TEST(KestrelArtPipeline, RejectsAnAssetCoveredOnlyByACatchAll)
    {
        const fs::path project = StageProject("catchall");
        const fs::path source = project / "Assets" / "Models" / "Buildings" / "Hut";
        const fs::path unregistered = project / "Assets" / "Models" / "Props" / "Unregistered";
        fs::create_directories(unregistered);
        for (const char* file : { "Hut.gltf", "Hut.bin", "Hut.gltf.oloimport", "Hut.oloassetspec" })
            fs::copy_file(source / file, unregistered / file);
        for (const char* part : { "HutSnow.gltf", "HutStone.gltf", "HutStoneSnow.gltf" })
            Rewrite(unregistered / "Hut.oloassetspec", part, "Hut.gltf");
        const fs::path registerFile = RegisterFile(project);
        YAML::Node root = YAML::LoadFile(registerFile.string());
        YAML::Node catchAll;
        catchAll["Path"] = "Models/";
        catchAll["Licence"] = "KESTREL-Proprietary";
        root["Assets"].push_back(catchAll);
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(unregistered / "Hut.oloassetspec", Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "Assets/Models/Props/Unregistered/Hut.gltf is covered only by the register entry Models/")) << report.Describe().ToView();
        // The committed asset beside it keeps its own entry and still passes.
        EXPECT_TRUE(ValidateFile(source / "Hut.oloassetspec", Config(project)).Passed());
    }

    // The material library is one flat folder of shared maps, so a folder entry would vouch for
    // any downloaded texture dropped into it: every library file needs an entry naming it.
    TEST(KestrelArtPipeline, RejectsALibraryMapCoveredOnlyByItsFolder)
    {
        const fs::path project = StageProject("library");
        const fs::path library = project / "Assets" / "Materials" / "Library";
        const std::vector<unsigned char> png = PngBytes(256, 256);
        WriteText(library / "Downloaded.png", std::string(png.begin(), png.end()));
        std::ofstream(library / "Downloaded.png.oloimport") << "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n";
        const fs::path gltf = project / "Assets" / kPilots[0].Gltf;
        nlohmann::json doc = ReadJson(gltf);
        doc["images"].push_back({ { "uri", "../../../Materials/Library/Downloaded.png" } });
        WriteJson(gltf, doc);
        const fs::path registerFile = RegisterFile(project);
        YAML::Node root = YAML::LoadFile(registerFile.string());
        YAML::Node folder;
        folder["Path"] = "Materials/Library/";
        folder["Licence"] = "KESTREL-Proprietary";
        root["Assets"].push_back(folder);
        std::ofstream(registerFile) << YAML::Dump(root);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "Assets/Materials/Library/Downloaded.png is covered only by the register entry Materials/Library/; a file under Materials/ needs an entry naming it"))
            << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, AMalformedRegisterNamesTheFileAndTheField)
    {
        const fs::path project = StageProject("malformed");
        const fs::path registerFile = RegisterFile(project);
        Rewrite(registerFile, "Commercial: true", "Commercial: perhaps");
        try
        {
            (void)Config(project);
            FAIL() << "a non-bool Commercial loaded";
        }
        catch (const std::runtime_error& error)
        {
            EXPECT_NE(std::string(error.what()).find("Credits.yaml"), std::string::npos) << error.what();
            EXPECT_NE(std::string(error.what()).find("Commercial has the wrong type"), std::string::npos) << error.what();
        }
        const fs::path again = StageProject("malformed-height");
        EditKind(again, "LiftTower", "Height", YAML::Load("[tall, 20]"));
        try
        {
            (void)Config(again);
            FAIL() << "a non-numeric Height loaded";
        }
        catch (const std::runtime_error& error)
        {
            EXPECT_NE(std::string(error.what()).find("Height must hold numbers"), std::string::npos) << error.what();
        }
    }

    // --- pivot ---------------------------------------------------------------------------------

    TEST(KestrelArtPipeline, RejectsAPivotOffTheMiddleOfTheFootprint)
    {
        const fs::path project = StageProject("pivot-lateral");
        EditRoots(project / "Assets" / kPilots[0].Gltf, [](nlohmann::json& node)
                  { node["translation"] = { 2.0, 0.0, 0.0 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "m off the middle of its footprint")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsABaseBelowGroundLevel)
    {
        const fs::path project = StageProject("pivot-ground");
        EditRoots(project / "Assets" / kPilots[1].Gltf, [](nlohmann::json& node)
                  { node["translation"] = { 0.0, -7.0, 0.0 }; }); // deeper than any building's foundation may reach
        const Report report = ValidateFile(project / "Assets" / kPilots[1].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "the pivot must be at ground level")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsACarrierNotHangingFromItsPivot)
    {
        const fs::path project = StageProject("pivot-top");
        EditRoots(project / "Assets" / "Models" / "Lifts" / "SingleChair" / "SingleChairCarrier.gltf", [](nlohmann::json& node)
                  { node["translation"] = { 0.0, -1.0, 0.0 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "the pivot must be at the grip on top")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAStationPivotOutsideItsFootprint)
    {
        const fs::path project = StageProject("pivot-anchor");
        EditRoots(project / "Assets" / "Models" / "Lifts" / "SingleChair" / "SingleChairValleyStation.gltf", [](nlohmann::json& node)
                  { node["translation"] = { 20.0, 0.0, 0.0 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "its pivot lies outside its own footprint")) << report.Describe().ToView();
    }

    // --- footprint -----------------------------------------------------------------------------

    TEST(KestrelArtPipeline, RejectsAPartStandingOutsideItsFootprint)
    {
        const fs::path project = StageProject("footprint");
        const fs::path spec = project / "Assets" / kPilots[0].Spec;
        YAML::Node root = YAML::LoadFile(spec.string());
        root["AssetSpec"]["Parts"][0]["Footprint"] = YAML::Load("[-0.1, -0.1, 0.1, 0.1]");
        std::ofstream(spec) << YAML::Dump(root);
        const Report report = ValidateFile(spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "outside its declared Footprint")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAGroundedPartWithoutAFootprint)
    {
        const fs::path project = StageProject("no-footprint");
        const fs::path spec = project / "Assets" / kPilots[1].Spec;
        YAML::Node root = YAML::LoadFile(spec.string());
        root["AssetSpec"]["Parts"][0].remove("Footprint");
        std::ofstream(spec) << YAML::Dump(root);
        const Report report = ValidateFile(spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "declares no Footprint, which every Building needs")) << report.Describe().ToView();
    }

    // --- LOD chain ------------------------------------------------------------------------------

    TEST(KestrelArtPipeline, RejectsAnLodChainThatDoesNotFall)
    {
        const fs::path project = StageProject("lod-flat");
        Rewrite(project / "Assets" / kPilots[2].Spec, "[LodenLOD0.gltf, LodenLOD1.gltf, LodenLOD2.gltf]", "[LodenLOD0.gltf, LodenLOD0.gltf, LodenLOD2.gltf]");
        const Report report = ValidateFile(project / "Assets" / kPilots[2].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "triangles, not fewer than LOD 0's")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAnLodChainWhoseErrorFalls)
    {
        // The coarse levels swapped: LOD 2's error 0.014 comes before LOD 1's 0.004.
        const fs::path project = StageProject("lod-order");
        Rewrite(project / "Assets" / kPilots[2].Spec, "[LodenLOD0.gltf, LodenLOD1.gltf, LodenLOD2.gltf]", "[LodenLOD0.gltf, LodenLOD2.gltf, LodenLOD1.gltf]");
        const Report report = ValidateFile(project / "Assets" / kPilots[2].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "LOD 2's error")) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "the chain is not monotone")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsTooFewLodLevels)
    {
        const fs::path project = StageProject("lod-count");
        EditKind(project, "LiftTower", "MinLodLevels", YAML::Node(9));
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "LOD level(s), the LiftTower rules need 9")) << report.Describe().ToView();
    }

    // --- maps -----------------------------------------------------------------------------------

    // Give a staged glTF's first material a colour map of its own, saved import settings included.
    void AddOwnMap(const fs::path& gltf, const char* name, int width, int height)
    {
        const fs::path image = gltf.parent_path() / name;
        const std::vector<unsigned char> png = PngBytes(width, height);
        WriteText(image, std::string(png.begin(), png.end()));
        std::ofstream(image.string() + ".oloimport") << "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n";
        nlohmann::json doc = ReadJson(gltf);
        doc["images"].push_back({ { "uri", name } });
        doc["textures"].push_back({ { "source", doc["images"].size() - 1 } });
        doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = { { "index", doc["textures"].size() - 1 } };
        WriteJson(gltf, doc);
    }

    // A part's limit covers its own maps: 1024 x 1024 in BC7 with mips is 1.3 MiB.
    TEST(KestrelArtPipeline, RejectsMapsOverTheMemoryBudget)
    {
        const fs::path project = StageProject("mib");
        EditKind(project, "LiftTower", "MaxTextureMiB", YAML::Node(0.5));
        const Report clean = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_TRUE(clean.Passed()) << "the tower has only library maps\n"
                                    << clean.Describe().ToView();
        ASSERT_FALSE(clean.Parts.IsEmpty());
        EXPECT_GT(clean.Parts[0].LibraryTextureMiB, 0.5) << clean.Describe().ToView();
        AddOwnMap(project / "Assets" / kPilots[0].Gltf, "Own.png", 1024, 1024);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "its own maps take 1.3 MiB, over the LiftTower budget of 0.5 MiB")) << report.Describe().ToView();
    }

    // Edit the Library entry of the staged ArtPipeline.yaml.
    void EditLibrary(const fs::path& project, const char* key, const YAML::Node& value)
    {
        const fs::path file = project / "Tools" / "ArtPipeline" / "ArtPipeline.yaml";
        YAML::Node root = YAML::LoadFile(file.string());
        root["ArtPipeline"]["Library"][key] = value;
        std::ofstream(file) << YAML::Dump(root);
    }

    TEST(KestrelArtPipeline, RejectsALibraryOverItsMemoryBudget)
    {
        const fs::path project = StageProject("library-mib");
        EditLibrary(project, "MaxTextureMiB", YAML::Node(20.0));
        const LibraryReport report = ValidateLibrary(Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "MiB, over its budget of 20.0 MiB")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsALibraryMapOverTheLibrarysSize)
    {
        const fs::path project = StageProject("library-size");
        EditLibrary(project, "MaxTextureSize", YAML::Node(512));
        EXPECT_TRUE(Fails(ValidateLibrary(Config(project)), "over the library budget of 512"));
        // A part that names the map fails with it, by the library's limit and not its kind's.
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_TRUE(Fails(report, "over the library budget of 512")) << report.Describe().ToView();
        EXPECT_FALSE(Fails(report, "over the LiftTower budget of")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAMissingLibraryFolder)
    {
        const fs::path project = StageProject("library-missing");
        EditLibrary(project, "Root", YAML::Node("Materials/Nowhere/"));
        EXPECT_TRUE(Fails(ValidateLibrary(Config(project)), "the library"));
    }

    TEST(KestrelArtPipeline, RejectsANonPowerOfTwoMap)
    {
        const fs::path project = StageProject("npot");
        const fs::path gltf = project / "Assets" / kPilots[0].Gltf;
        AddOwnMap(gltf, "Odd.png", 1000, 1000);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "Odd.png is 1000x1000, not a power of two")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAMapEmbeddedAsADataUri)
    {
        const fs::path project = StageProject("embedded-uri");
        const fs::path gltf = project / "Assets" / kPilots[0].Gltf;
        nlohmann::json doc = ReadJson(gltf);
        doc["images"].push_back({ { "name", "Inline" }, { "uri", "data:image/png;base64,iVBORw0KGgo=" } });
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "('Inline'): store maps as files beside the model")) << report.Describe().ToView();
    }

    // A binary glTF: its JSON chunk is read (so its maps are counted), and a map stored in its
    // binary chunk fails instead of validating as "0 maps, 0.0 MiB".
    TEST(KestrelArtPipeline, RejectsAGlbWithAnEmbeddedMap)
    {
        const fs::path project = StageProject("glb");
        const fs::path folder = project / "Assets" / "Models" / "Lifts" / "SingleChair";
        nlohmann::json doc = ReadJson(folder / "SingleChairTower.gltf");
        std::string bin = ReadText(folder / doc["buffers"][0]["uri"].get<std::string>());
        while (bin.size() % 4 != 0)
            bin.push_back('\0');
        const std::vector<unsigned char> png = PngBytes(4096, 4);
        const sizet offset = bin.size();
        bin.append(png.begin(), png.end());
        while (bin.size() % 4 != 0)
            bin.push_back('\0');
        doc["buffers"] = nlohmann::json::array({ { { "byteLength", bin.size() } } });
        doc["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", offset }, { "byteLength", png.size() } });
        doc["images"].push_back({ { "name", "Packed" }, { "bufferView", doc["bufferViews"].size() - 1 }, { "mimeType", "image/png" } });
        std::string json = doc.dump();
        while (json.size() % 4 != 0)
            json.push_back(' ');
        const auto word = [](std::string& out, u32 value)
        { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
        std::string glb;
        word(glb, 0x46546C67);
        word(glb, 2);
        word(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
        word(glb, static_cast<u32>(json.size()));
        word(glb, 0x4E4F534A);
        glb += json;
        word(glb, static_cast<u32>(bin.size()));
        word(glb, 0x004E4942);
        glb += bin;
        WriteText(folder / "PackedTower.glb", glb);
        WriteText(folder / "PackedTower.oloassetspec",
                  "AssetSpec:\n  Version: 1\n  Parts:\n    - Mesh: PackedTower.glb\n      Kind: LiftTower\n      Size: [3.2, 9.3, 2.2]\n"
                  "      Footprint: [-1.6, -1.1, 1.6, 1.1]\n");
        const Report report = ValidateFile(folder / "PackedTower.oloassetspec", Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "PackedTower.glb embeds image")) << report.Describe().ToView();
        EXPECT_TRUE(Fails(report, "('Packed'): store maps as files beside the model")) << report.Describe().ToView();
        // The JSON chunk was read: the tower's external library maps are counted as before.
        ASSERT_FALSE(report.Parts.IsEmpty());
        EXPECT_GT(report.Parts[0].TextureCount, 0u) << report.Describe().ToView();
    }

    // --- unit and up axis held by a node ---------------------------------------------------------

    TEST(KestrelArtPipeline, RejectsAScaleStoredAsAMatrix)
    {
        // A centimetre rig: the skier's root carries 0.01 as a matrix, not TRS. The skinned
        // mesh is measured in its bind pose, so only the node check can see it.
        const fs::path project = StageProject("matrix");
        EditRoots(project / "Assets" / kPilots[2].Gltf, [](nlohmann::json& node)
                  {
                      node.erase("translation");
                      node["matrix"] = { 0.01, 0, 0, 0, 0, 0.01, 0, 0, 0, 0, 0.01, 0, 0, 0, 0, 1 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[2].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "scales by [0.01, 0.01, 0.01]: apply the scale before export")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsARotatedSkinnedRoot)
    {
        // A Z-up rig turned upright by its root: the bind-pose bounds are already upright.
        const fs::path project = StageProject("skin-rotation");
        EditRoots(project / "Assets" / kPilots[2].Gltf, [](nlohmann::json& node)
                  { node["rotation"] = { -0.70710678, 0.0, 0.0, 0.70710678 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[2].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "rotates a skinned mesh")) << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsAMirroringMatrix)
    {
        // Unit column lengths, so the scale check passes; the negative determinant flips it.
        const fs::path project = StageProject("mirror");
        EditRoots(project / "Assets" / kPilots[0].Gltf, [](nlohmann::json& node)
                  { node["matrix"] = { -1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; });
        const Report report = ValidateFile(project / "Assets" / kPilots[0].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "mirrors the model (negative determinant)")) << report.Describe().ToView();
        EXPECT_FALSE(Fails(report, "apply the scale before export")) << "the mirror is not a scale: " << report.Describe().ToView();
    }

    TEST(KestrelArtPipeline, RejectsARotatedArmatureUnderAWrapperRoot)
    {
        // A plain wrapper at the scene root, the rotation one level down on the skeleton root.
        const fs::path project = StageProject("skin-wrapper");
        const fs::path gltf = project / "Assets" / kPilots[2].Gltf;
        nlohmann::json doc = ReadJson(gltf);
        auto& roots = doc["scenes"][doc.value("scene", 0)]["nodes"];
        const int armature = roots[0].get<int>();
        doc["nodes"][armature]["rotation"] = { -0.70710678, 0.0, 0.0, 0.70710678 };
        doc["nodes"].push_back({ { "name", "Wrapper" }, { "children", { armature } } });
        roots[0] = doc["nodes"].size() - 1;
        WriteJson(gltf, doc);
        const Report report = ValidateFile(project / "Assets" / kPilots[2].Spec, Config(project));
        EXPECT_FALSE(report.Passed());
        EXPECT_TRUE(Fails(report, "above the skeleton rotates a skinned mesh")) << report.Describe().ToView();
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
