// OLO_TEST_LAYER: plumbing
// =============================================================================
// GPUSceneAntiDuplicationRatchetTest.cpp
//
// The ratchet the GPU Scene epic asked for (issue #994, parent #977).
//
// One raster path — Scene::SubmitMeshSourceClassic through Renderer3D::DrawMesh
// — renders through the canonical instance/material records. The failure mode
// the epic exists to prevent is not that path regressing; it is the NEXT path
// quietly growing a second scene representation, because doing so is always
// locally easier than routing through the records. Nothing in a compiler or a
// pixel test notices that.
//
// So this test enumerates it. The duplication it recognises is the concrete
// one: assembling a draw's PREVIOUS-FRAME transform truth outside the GPU Scene
// — the per-entity previous-transform cache, or any assignment into a
// PrevTransform / prevTransform lane. Those are the mechanisms, and searching
// for the mechanism rather than a type name is deliberate: a new path that
// invents a third way to carry previous-frame truth is a new mechanism and
// belongs in kMarkers, not in a gap around it.
//
// Every file that does it must be named in GPUSceneLegacyAdapters.h, and every
// name there must still do it. The first direction stops new duplication; the
// second stops the list from outliving the duplication and turning into
// decoration.
//
// Classification: L1 / plumbing (source scan, no GL context).
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneLegacyAdapters.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // The repo root, found by walking up from the working directory until
        // the engine source tree appears. The test binary runs from the repo
        // root (docs/testing.md), but a ctest working directory that differs
        // should skip cleanly rather than pass vacuously.
        [[nodiscard]] fs::path ResolveRepoRoot()
        {
            fs::path current = fs::current_path();
            for (int depth = 0; depth < 8; ++depth)
            {
                if (fs::exists(current / "OloEngine" / "src" / "OloEngine" / "Renderer" / "Renderer3D.h"))
                {
                    return current;
                }
                if (!current.has_parent_path() || current.parent_path() == current)
                {
                    break;
                }
                current = current.parent_path();
            }
            return {};
        }

        [[nodiscard]] std::string ReadWholeFile(const fs::path& path)
        {
            std::ifstream stream(path, std::ios::binary);
            std::ostringstream buffer;
            buffer << stream.rdbuf();
            return buffer.str();
        }

        // Comments are not code: the adapters are discussed in several headers
        // that assemble nothing, and this very file names the markers it looks
        // for. Both comment forms go — a `/* ... */` block spanning a marker
        // would otherwise fail the ratchet for a file that duplicates nothing,
        // and that is the failure mode that gets a ratchet deleted.
        //
        // This is not a parser: a `//` inside a string literal still ends the
        // line early. Acceptable here because the markers are assignment syntax,
        // which does not appear inside string literals in this tree — and it is
        // why the scan is deliberately narrow rather than "anything that
        // mentions transforms".
        [[nodiscard]] std::string StripComments(const std::string& source)
        {
            std::string withoutBlocks;
            withoutBlocks.reserve(source.size());
            for (std::size_t i = 0; i < source.size();)
            {
                if (source.compare(i, 2, "/*") == 0)
                {
                    const std::size_t close = source.find("*/", i + 2);
                    const std::size_t stop = close == std::string::npos ? source.size() : close + 2;
                    // Newlines survive, so stripping a block cannot join two
                    // lines into a marker that neither line contains.
                    for (std::size_t j = i; j < stop; ++j)
                    {
                        if (source[j] == '\n')
                        {
                            withoutBlocks.push_back('\n');
                        }
                    }
                    if (close == std::string::npos)
                    {
                        break;
                    }
                    i = stop;
                    continue;
                }
                withoutBlocks.push_back(source[i]);
                ++i;
            }

            std::string code;
            code.reserve(withoutBlocks.size());
            std::istringstream lines(withoutBlocks);
            for (std::string line; std::getline(lines, line);)
            {
                const auto comment = line.find("//");
                code.append(comment == std::string::npos ? line : line.substr(0, comment));
                code.push_back('\n');
            }
            return code;
        }

        constexpr std::string_view kPlacementHeader = "OloEngine/src/OloEngine/Renderer/Instancing/InstanceData.h";
        constexpr std::string_view kCommandHeader = "OloEngine/src/OloEngine/Renderer/Commands/RenderCommand.h";

        // A caller can turn a seed into history by changing the current
        // pose afterwards. Track each simple receiver at its first seed's
        // depth. Nested blocks and braced initializers balance without
        // discarding outer seeds. Treat implicit member access and this-> alike.
        [[nodiscard]] bool OverwritesInitializedPose(const std::string& code)
        {
            if (!code.contains("InitializePlacement") && !code.contains("SetStaticTransform"))
            {
                return false;
            }
            static const std::regex kEvents{
                R"([{}]|\b(?:(\w+)\s*(?:\.|->)\s*)?(?:(InitializePlacement|SetStaticTransform)\s*\(|[Tt]ransform\s*=(?!=)))"
            };
            std::map<std::string, std::size_t> initialized;
            std::size_t depth = 0;
            for (std::sregex_iterator it(code.begin(), code.end(), kEvents), end; it != end; ++it)
            {
                const auto& event = *it;
                if (*event[0].first == '{')
                {
                    ++depth;
                    continue;
                }
                if (*event[0].first == '}')
                {
                    std::erase_if(initialized, [depth](const auto& seed)
                                  { return seed.second == depth; });
                    if (depth > 0)
                    {
                        --depth;
                    }
                    continue;
                }
                const auto receiver = event[1].matched ? event[1].str() : "this";
                if (event[2].matched)
                {
                    initialized.try_emplace(receiver, depth);
                }
                else if (initialized.contains(receiver))
                {
                    return true;
                }
            }
            return false;
        }

        // The mechanisms that carry previous-frame transform truth outside the
        // GPU Scene. `GetAndRecordPrevTransform` and its instanced sibling are
        // the per-entity cache; the assignment forms catch a path that writes a
        // previous-frame lane directly, whatever it names the variable.
        [[nodiscard]] bool DuplicatesTransformTruth(const std::string& source, std::string_view file)
        {
            // Copying current to previous can also start a rolling history
            // update. Exclude only the two complete initialization helpers.
            auto code = StripComments(source);
            if (file == kPlacementHeader)
            {
                static const std::regex kPlacement{
                    R"(\bvoid InitializePlacement\(\)\s*\{\s*Normal = glm::transpose\(glm::inverse\(Transform\)\);\s*)"
                    R"(this->PrevTransform = this->Transform;\s*\})"
                };
                code = std::regex_replace(code, kPlacement, "", std::regex_constants::format_first_only);
            }
            else if (file == kCommandHeader)
            {
                static const std::regex kStaticDraw{
                    R"(\bvoid SetStaticTransform\(const glm::mat4& model\)\s*\{\s*transform = model;\s*)"
                    R"(this->prevTransform = this->transform;\s*\})"
                };
                code = std::regex_replace(code, kStaticDraw, "", std::regex_constants::format_first_only);
            }
            static const std::regex kMarkers{
                R"(GetAndRecordPrev(?:Transform|InstanceTransforms)|(?:\.|->)[Pp]rev[Tt]ransform\s*=[^=])"
            };
            return std::regex_search(code, kMarkers) || OverwritesInitializedPose(code);
        }

        [[nodiscard]] std::set<std::string> ScanEngineSources(const fs::path& root)
        {
            std::set<std::string> duplicating;
            const fs::path engine = root / "OloEngine" / "src";
            for (const fs::directory_entry& entry : fs::recursive_directory_iterator(engine))
            {
                if (!entry.is_regular_file())
                {
                    continue;
                }
                const fs::path& path = entry.path();
                const std::string extension = path.extension().string();
                if (extension != ".cpp" && extension != ".h")
                {
                    continue;
                }
                const auto file = path.lexically_relative(root).generic_string();
                if (DuplicatesTransformTruth(ReadWholeFile(path), file))
                {
                    duplicating.insert(file);
                }
            }
            return duplicating;
        }
    } // namespace

    TEST(GPUSceneAntiDuplicationRatchet, OnlyExactSelfSeedsAreInitialization)
    {
        const std::string placement = "void InitializePlacement() { Normal = glm::transpose(glm::inverse(Transform)); "
                                      "this->PrevTransform = this->Transform; }";
        const std::string draw = "void SetStaticTransform(const glm::mat4& model) { transform = model; "
                                 "this->prevTransform = this->transform; }";
        EXPECT_FALSE(DuplicatesTransformTruth(placement, kPlacementHeader));
        EXPECT_FALSE(DuplicatesTransformTruth(draw, kCommandHeader));
        EXPECT_TRUE(DuplicatesTransformTruth(placement, "Tracker.h"));
        EXPECT_TRUE(DuplicatesTransformTruth(draw, "Tracker.h"));
        EXPECT_TRUE(DuplicatesTransformTruth("this->PrevTransform = this->Transform; this->Transform = next;", "Tracker.h"));
        EXPECT_TRUE(DuplicatesTransformTruth(placement + "this->PrevTransform = this->Transform; this->Transform = next;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth(draw + "this->prevTransform = this->transform; this->transform = next;", kCommandHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("otherthis->PrevTransform = this->Transform;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("this->PrevTransform = other->Transform;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("this->PrevTransform = this->Transform * delta;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth(draw + "cmd->prevTransform = old;", kCommandHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("inst.PrevTransform = inst.Transform;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("GetAndRecordPrevInstanceTransforms(key, poses);", kCommandHeader));
    }

    TEST(GPUSceneAntiDuplicationRatchet, InitializingThenChangingTheSamePoseKeepsHistory)
    {
        EXPECT_TRUE(DuplicatesTransformTruth("cmd->SetStaticTransform(previous); cmd->transform = current;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("inst.InitializePlacement(); inst.Color = tint; inst.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("inst.InitializePlacement(); inst.Color = glm::vec4{1.0f}; inst.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("cmd->SetStaticTransform(glm::mat4{1.0f}); cmd->transform = current;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("inst.InitializePlacement(); { other.Transform ={}; } inst.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("a.InitializePlacement(); { a.InitializePlacement(); } a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InitializePlacement(); Transform = next;", kPlacementHeader));
        EXPECT_TRUE(DuplicatesTransformTruth("SetStaticTransform(previous); this->transform = next;", kCommandHeader));
        EXPECT_FALSE(DuplicatesTransformTruth("inst.Transform = pose; inst.InitializePlacement();", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("a.InitializePlacement(); b.Transform = pose;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("a.InitializePlacement(); if (a.Transform == pose) { return; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("{ a.InitializePlacement(); } { a.Transform = pose; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("a.InitializePlacement(); { cmd->SetStaticTransform(pose); } cmd->transform = next;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, NewAndTransientGeometryStartsStationary)
    {
        glm::mat4 pose(1.0f);
        pose[0][0] = 2.0f;
        pose[3][2] = 17.0f;
        InstanceData placement;
        placement.Transform = pose;
        placement.InitializePlacement();
        EXPECT_TRUE(Math::BitwiseEqual(placement.PrevTransform, pose));
        EXPECT_FLOAT_EQ(placement.Normal[0][0], 0.5f);

        DrawMeshCommand debug{};
        debug.SetStaticTransform(pose);
        EXPECT_TRUE(Math::BitwiseEqual(debug.transform, pose));
        EXPECT_TRUE(Math::BitwiseEqual(debug.prevTransform, pose));
    }

    TEST(GPUSceneAntiDuplicationRatchet, EveryDuplicatingSourceIsANamedLegacyAdapter)
    {
        const fs::path root = ResolveRepoRoot();
        if (root.empty())
        {
            GTEST_SKIP() << "engine source tree not reachable from the working directory";
        }

        const std::set<std::string> duplicating = ScanEngineSources(root);
        // Anti-vacuity: the scan must see the sites that exist today. A regex
        // that silently stopped matching would otherwise turn this whole test
        // into a green no-op, which is the one failure a ratchet cannot have.
        ASSERT_FALSE(duplicating.empty()) << "the duplication scan matched nothing at all";

        std::string unnamed;
        for (const std::string& file : duplicating)
        {
            const bool named = std::ranges::any_of(GPUSceneLegacyAdapters::kAdapters,
                                                   [&](const GPUSceneLegacyAdapters::Adapter& adapter)
                                                   { return adapter.m_File == file; });
            if (!named)
            {
                unnamed += (unnamed.empty() ? "" : ", ") + file;
            }
        }

        EXPECT_TRUE(unnamed.empty())
            << "new code assembles previous-frame transform truth outside the GPU Scene records.\n"
               "Consume a GPUSceneDrawLink (see Scene::SubmitMeshSourceClassic). Unnamed: "
            << unnamed;
    }

    TEST(GPUSceneAntiDuplicationRatchet, EveryNamedLegacyAdapterStillDuplicates)
    {
        const fs::path root = ResolveRepoRoot();
        if (root.empty())
        {
            GTEST_SKIP() << "engine source tree not reachable from the working directory";
        }

        const std::set<std::string> duplicating = ScanEngineSources(root);
        std::string stale;
        for (const GPUSceneLegacyAdapters::Adapter& adapter : GPUSceneLegacyAdapters::kAdapters)
        {
            EXPECT_TRUE(fs::exists(root / adapter.m_File))
                << "named legacy adapter points at a file that no longer exists: " << adapter.m_File;
            if (!duplicating.contains(std::string(adapter.m_File)))
            {
                stale += (stale.empty() ? "" : ", ") + std::string(adapter.m_File);
            }
        }

        EXPECT_TRUE(stale.empty()) << "a named legacy adapter no longer duplicates transform truth — it was migrated,\n"
                                      "so delete its entry from GPUSceneLegacyAdapters.h and let the list shrink. "
                                      "Stale: "
                                   << stale;
    }

    TEST(GPUSceneAntiDuplicationRatchet, AdapterEntriesAreUsableDocumentation)
    {
        // An adapter whose entry says nothing is worse than no entry: it passes
        // the ratchet while telling the next reader nothing about how to remove
        // it. Names and exit conditions are therefore required, and unique.
        std::set<std::string_view> files;
        for (const GPUSceneLegacyAdapters::Adapter& adapter : GPUSceneLegacyAdapters::kAdapters)
        {
            EXPECT_FALSE(adapter.m_Name.empty()) << adapter.m_File << " has no name";
            EXPECT_GT(adapter.m_Exit.size(), 20u)
                << adapter.m_File << " has no usable exit condition; say what has to be true before it can go";
            EXPECT_TRUE(files.insert(adapter.m_File).second) << "duplicate adapter entry for " << adapter.m_File;
            if (adapter.m_UnsupportedCategory.has_value())
            {
                // A category that submits geometry the records cannot carry has
                // to be one the profiler can name, or the diagnostics criterion
                // ("unsupported geometry never disappears silently") is not met.
                EXPECT_LT(static_cast<u32>(*adapter.m_UnsupportedCategory),
                          static_cast<u32>(GPUSceneUnsupportedCategory::Count));
                EXPECT_STRNE(GetGPUSceneUnsupportedCategoryName(*adapter.m_UnsupportedCategory), "Unknown");
            }
        }
    }
} // namespace OloEngine::Tests
