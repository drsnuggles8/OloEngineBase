// =============================================================================
// FoliageImpostorPlacementTest.cpp
//
// Pins the placement/sizing contract shared by the two foliage vertex stages
// (issue #953). Both draw the SAME instance stream — FoliageRenderer emits one
// `{PositionScale, RotationHeight, ColorAlpha}` per plant — so they must agree
// on what that stream means. They did not:
//
//   * positions are TERRAIN-LOCAL (FoliageRenderer::GenerateInstances derives
//     x/z from tile coordinates starting at 0, and y from
//     `GetHeightAt() * heightScale` with no base offset), and become world
//     positions only through the owning terrain's transform, which
//     CommandDispatch::DrawFoliageLayer uploads as the single instance entry.
//     Foliage_Instance.glsl multiplied through it; Foliage_Impostor.glsl
//     subtracted the render origin directly instead, on the belief that the
//     positions were already absolute world. No island in Drift sits at the
//     origin, so every impostor card rendered at its island's LOCAL
//     coordinates — all six islands' pines in one heap over open water near
//     (0,0,0), above anything the terrain can reach. From the boat that reads
//     as a swarm of dark specks hanging in the sky, which is how it was
//     reported, and it is why the search started at "sky/atmosphere bug".
//
//   * the per-instance world height lives in `a_RotationHeight.y`. The meshes
//     are authored unit-height (pine.obj spans y in [0,1]), so a card sized
//     without it is short by that whole factor — a 9-16 m pine drew as a
//     ~1.5 m card the moment it crossed ImpostorStartDistance.
//
// Source-text assertions rather than a render, because the failure mode is a
// shader silently diverging from its sibling: a GPU test would only catch it in
// a scene whose terrain is NOT at the origin, and the visual result (foliage
// slightly misplaced, or absent at range) is easy to read as art. Text is also
// what makes this cheap enough to run in headless CI, where the #953 repro
// (a large viewport, an island off the origin) does not exist.
//
// OLO_TEST_LAYER: unit
// =============================================================================

#include "OloEnginePCH.h"
#include "TestPaths.h"

#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    [[nodiscard]] std::string ReadShader(const char* name)
    {
        const fs::path path = fs::path{ OLO_TEST_EDITOR_ROOT } / "assets" / "shaders" / name;
        std::ifstream in(path);
        if (!in)
            return {};
        std::ostringstream oss;
        oss << in.rdbuf();
        return oss.str();
    }

    /// Splice `#include "include/X.glsl"` directives with the include file's
    /// text, one level deep. The impostor card's vertex stage lives in a shared
    /// include (FoliageImpostorVertexStage.glsl) so the forward and deferred
    /// programs cannot drift; the placement rules below are asserted on the
    /// text that actually reaches the compiler, which is the spliced form.
    [[nodiscard]] std::string ExpandIncludes(const std::string& stage)
    {
        std::string out;
        std::istringstream in(stage);
        std::string line;
        while (std::getline(in, line))
        {
            const auto inc = line.find("#include \"include/");
            if (inc != std::string::npos)
            {
                const auto start = line.find('"', inc) + 1;
                const auto end = line.find('"', start);
                const std::string rel = line.substr(start, end - start); // include/X.glsl
                const fs::path path = fs::path{ OLO_TEST_EDITOR_ROOT } / "assets" / "shaders" / rel;
                std::ifstream file(path);
                if (file)
                {
                    std::ostringstream oss;
                    oss << file.rdbuf();
                    out += oss.str();
                    out += '\n';
                    continue;
                }
            }
            out += line;
            out += '\n';
        }
        return out;
    }

    /// The vertex stage only — `#type fragment` onward is a different program
    /// and has its own instance-transform-free coordinate conventions. Shared-stage
    /// includes are spliced in, so both impostor programs are pinned by the
    /// same assertions.
    [[nodiscard]] std::string VertexStageOf(const std::string& source)
    {
        const auto vs = source.find("#type vertex");
        if (vs == std::string::npos)
            return {};
        const auto fsStart = source.find("#type fragment", vs);
        return ExpandIncludes(source.substr(vs, (fsStart == std::string::npos) ? std::string::npos : fsStart - vs));
    }

    /// Strip // and /* */ comments so a doc comment quoting an expression can
    /// never satisfy (or break) an assertion about the CODE.
    [[nodiscard]] std::string StripComments(const std::string& src)
    {
        std::string out;
        out.reserve(src.size());
        for (std::size_t i = 0; i < src.size();)
        {
            if (src.compare(i, 2, "//") == 0)
            {
                while (i < src.size() && src[i] != '\n')
                    ++i;
            }
            else if (src.compare(i, 2, "/*") == 0)
            {
                const auto end = src.find("*/", i + 2);
                i = (end == std::string::npos) ? src.size() : end + 2;
            }
            else
            {
                out.push_back(src[i]);
                ++i;
            }
        }
        return out;
    }
} // namespace

// Both stages must place the instance stream the same way. This is the
// two-mirrors-drift guard: whichever stage is edited, the other has to keep up.
TEST(FoliageImpostorPlacementTest, BothFoliageStagesPlaceInstancesThroughTheTerrainTransform)
{
    for (const char* shader : { "Foliage_Instance.glsl", "Foliage_Impostor.glsl" })
    {
        const std::string source = ReadShader(shader);
        ASSERT_FALSE(source.empty()) << "could not read " << shader;

        const std::string vertex = StripComments(VertexStageOf(source));
        ASSERT_FALSE(vertex.empty()) << shader << " has no #type vertex stage";

        EXPECT_NE(vertex.find("resolvePlantMotion(uint(a_PlantRef), plant)"), std::string::npos) << shader;
        EXPECT_TRUE(vertex.find("plantParent.current * vec4(plant.positionScale.xyz") != std::string::npos ||
                    vertex.find("plantParent.current * vec4(instancePos") != std::string::npos)
            << shader << " must place the canonical terrain-local pivot through its owner (#953)";
        EXPECT_NE(vertex.find("plant.previousModel * vec4(plant.previousPositionScale.xyz"), std::string::npos)
            << shader << " must reproject from the same plant's prior placement";
        EXPECT_EQ(vertex.find("instances[0]"), std::string::npos) << shader;
    }
}

// A stream can name a plant the bound table does not have: the refs of an older publication, or a
// chunk whose rows are not resident. It must draw nothing, never the words at that address.
TEST(FoliageImpostorPlacementTest, ARefTheTableDoesNotHoldIsCollapsedBeforeItIsRead)
{
    const auto motion = StripComments(ReadShader("include/GPUSceneFoliage.glsl"));
    const auto chunkGuard = motion.find("if (chunkIndex >= t_Counts.y)");
    const auto chunkRead = motion.find("oloTreeChunk(chunkIndex)");
    const auto slotGuard = motion.find("if (slot >= oloTreeChunkCount(chunk)");
    const auto decode = motion.find("oloTreeDecode(chunk, slot)");
    ASSERT_NE(decode, std::string::npos);
    EXPECT_LT(chunkGuard, chunkRead);
    EXPECT_LT(chunkRead, slotGuard);
    EXPECT_LT(slotGuard, decode);
    for (const char* shader : { "FoliageInstanceVertexStage", "FoliageImpostorVertexStage", "FoliageDepthVertexStage" })
    {
        const auto vertex = StripComments(ReadShader((std::string("include/") + shader + ".glsl").c_str()));
        const auto resolve = vertex.find("if (!resolvePlantMotion(uint(a_PlantRef), plant))");
        ASSERT_NE(resolve, std::string::npos) << shader;
        const auto collapse = vertex.find("gl_Position = vec4(0.0, 0.0, -2.0, 1.0);", resolve);
        const auto firstUse = vertex.find("plant.", vertex.find('}', resolve));
        EXPECT_LT(collapse, vertex.find("return;", resolve)) << shader;
        EXPECT_LT(collapse, firstUse) << shader;
    }
}

// The specific regression: the impostor stage must not go back to treating the
// instance position as absolute world.
constexpr const char* kImpostorPrograms[] = { "Foliage_Impostor.glsl", "Foliage_Impostor_GBuffer.glsl",
                                              "Foliage_Impostor_DepthNormal.glsl" };

TEST(FoliageImpostorPlacementTest, ImpostorDoesNotTreatInstancePositionsAsAbsoluteWorld)
{
    for (const char* program : kImpostorPrograms)
    {
        SCOPED_TRACE(program);
        const std::string vertex = StripComments(VertexStageOf(ReadShader(program)));
        ASSERT_FALSE(vertex.empty());

        EXPECT_EQ(vertex.find("plant.positionScale.xyz - u_RenderOrigin"), std::string::npos)
            << "A plant's pivot is terrain-local. The parent record already accounts for the render origin.";
    }
}

// The bake centres each tile on the middle of the mesh's box, so the card has to stand
// there too, this frame and the last. A tree's middle is half its height up; a rock face
// reaches underground and leans, and half its height up put it up to 2 m too high.
TEST(FoliageImpostorPlacementTest, ImpostorCardIsAnchoredOnTheBakedMiddle)
{
    for (const char* program : kImpostorPrograms)
    {
        SCOPED_TRACE(program);
        const std::string vertex = StripComments(VertexStageOf(ReadShader(program)));
        EXPECT_NE(vertex.find("cardCenter = instWorld + foliageInstanceRotation(rotation) * u_ImpostorAnchor.xyz * (height * scale);"), std::string::npos);
        EXPECT_NE(vertex.find("foliageInstanceRotation(plant.previousRotationHeight.x) * u_ImpostorAnchor.xyz * previousSize"), std::string::npos);
    }
    // What a draw without an impostor of its own uploads: a unit-high plant on its foot.
    const OloEngine::ShaderBindingLayout::FoliageUBO neutral{};
    EXPECT_FLOAT_EQ(neutral.ImpostorAnchor.y, 0.5f);
    EXPECT_FLOAT_EQ(neutral.ImpostorAnchor.w, 0.0f);
}

TEST(FoliageImpostorPlacementTest, PreviousCardExtentUsesThePreviousPlantSize)
{
    for (const char* program : kImpostorPrograms)
    {
        SCOPED_TRACE(program);
        const std::string vertex = StripComments(VertexStageOf(ReadShader(program)));
        // A plant growing from 2 to 4 at unit scale and fixed LOD must still
        // reproject its edges at radius 1 for a bake radius of 0.5.
        EXPECT_NE(vertex.find("previousSize = plant.previousRotationHeight.y * plant.previousPositionScale.w * lodScalePrev;"), std::string::npos);
        EXPECT_NE(vertex.find("previousOffset = (a_TexCoord - 0.5) * (2.0 * u_ImpostorParams1.y * previousSize) * cardCrop;"), std::string::npos);
        EXPECT_NE(vertex.find("cardWorldPrev = foliageImpostorPoint(cardCenterPrev, u_PrevMeshViewPos.xyz, previousOffset);"), std::string::npos);
        EXPECT_NE(vertex.find("v_PrevCardWorld = cardWorldPrev;"), std::string::npos);
    }
}

// The card has to carry the per-instance height, or it is short by the whole
// unit-height-mesh factor.
TEST(FoliageImpostorPlacementTest, ImpostorCardRadiusUsesThePerInstanceHeight)
{
    for (const char* program : kImpostorPrograms)
    {
        SCOPED_TRACE(program);
        const std::string vertex = StripComments(VertexStageOf(ReadShader(program)));
        ASSERT_FALSE(vertex.empty());

        EXPECT_NE(vertex.find("float height = plant.rotationHeight.y;"), std::string::npos)
            << "Foliage_Impostor.glsl never reads the per-instance height. The foliage meshes are "
               "authored unit-height (pine.obj spans y in [0,1]) and the near path applies the world "
               "height itself (`localPos.y *= height * scale`), so a card sized from the bake radius "
               "and `scale` alone is short by that factor — issue #953 measured a 9-16 m pine drawn "
               "as a ~1.5 m card.";

        const auto radiusAt = vertex.find("float radius =");
        ASSERT_NE(radiusAt, std::string::npos) << "no card radius expression found";
        const std::string radiusExpr = vertex.substr(radiusAt, vertex.find(';', radiusAt) - radiusAt);
        EXPECT_NE(radiusExpr.find("height"), std::string::npos)
            << "the card radius expression does not include the per-instance height: " << radiusExpr;
    }
}

// The atlas is a picture of the near mesh, so the card must turn with it. Its own rotation
// once ran the other way: a tree changed its heading at the hand-over, and a rock that
// faces downhill looked into its slope.
TEST(FoliageImpostorPlacementTest, TheCardTurnsTheWayTheMeshTurns)
{
    const std::string sampling = StripComments(ReadShader("include/FoliageImpostorSampling.glsl"));
    const auto at = sampling.find("vec3 rotateY(vec3 v, float angle)");
    ASSERT_NE(at, std::string::npos);
    const std::string body = sampling.substr(at, sampling.find('}', at) - at);
    EXPECT_NE(body.find("foliageInstanceRotation(angle) * v"), std::string::npos) << body;
}
