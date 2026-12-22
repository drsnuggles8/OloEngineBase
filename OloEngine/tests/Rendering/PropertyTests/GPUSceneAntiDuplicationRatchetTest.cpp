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
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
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

        // This is a heuristic token scanner, not a C++ parser. It masks comments
        // and literals, checks cache calls and transform writes, and tracks simple
        // InstanceData, DrawMeshCommand and auto declarations, structured bindings,
        // control headers, function and lambda parameters, catches and constructor
        // initializers. Macro expansion, alias resolution and type lookup are out of scope.

        // Scan comments and literals together so a quote in a comment or a
        // comment opener inside a string cannot hide the code after it.
        [[nodiscard]] std::size_t LiteralEnd(const std::string& source, std::size_t start)
        {
            const char quote = source[start];
            if (quote == '"' && start > 0 && source[start - 1] == 'R')
            {
                const auto open = source.find('(', start + 1);
                if (open != std::string::npos && open - start <= 17)
                {
                    const auto terminator = ")" + source.substr(start + 1, open - start - 1) + "\"";
                    const auto close = source.find(terminator, open + 1);
                    return close == std::string::npos ? source.size() : close + terminator.size();
                }
            }

            for (std::size_t i = start + 1; i < source.size(); ++i)
            {
                if (source[i] == quote)
                {
                    return i + 1;
                }
                if (source[i] == '\\' && i + 1 < source.size())
                {
                    ++i;
                }
            }
            return source.size();
        }

        [[nodiscard]] std::string StripCommentsAndLiterals(const std::string& source)
        {
            std::string code = source;
            for (std::size_t i = 0; i < source.size();)
            {
                std::size_t stop;
                if (source.compare(i, 2, "//") == 0)
                {
                    stop = source.find('\n', i + 2);
                    while (stop != std::string::npos && source[stop - (source[stop - 1] == '\r' ? 2 : 1)] == '\\')
                    {
                        stop = source.find('\n', stop + 1);
                    }
                }
                else if (source.compare(i, 2, "/*") == 0)
                {
                    const auto close = source.find("*/", i + 2);
                    stop = close == std::string::npos ? source.size() : close + 2;
                }
                else if (std::isdigit(static_cast<unsigned char>(source[i])) &&
                         (i == 0 || !std::isalnum(static_cast<unsigned char>(source[i - 1]))))
                {
                    // Skip numeric tokens so 1'000 and 0xff'ff cannot open
                    // character literals. Leave the quote in u8'x' alone.
                    do
                    {
                        ++i;
                    } while (i < source.size() && (source[i] == '\'' || std::isalnum(static_cast<unsigned char>(source[i]))));
                    continue;
                }
                else if (source[i] == '"' || source[i] == '\'')
                {
                    stop = LiteralEnd(source, i);
                }
                else
                {
                    ++i;
                    continue;
                }

                for (; i < std::min(stop, source.size()); ++i)
                {
                    if (code[i] != '\n')
                    {
                        code[i] = ' ';
                    }
                }
            }
            return code;
        }

        constexpr std::string_view kSceneSource = "OloEngine/src/OloEngine/Renderer/GPUScene/GPUScene.cpp";
        constexpr std::string_view kPlacementHeader = "OloEngine/src/OloEngine/Renderer/Instancing/InstanceData.h";
        constexpr std::string_view kCommandHeader = "OloEngine/src/OloEngine/Renderer/Commands/RenderCommand.h";

        enum class Control
        {
            None,
            If,
            Other
        };

        struct PoseScope
        {
            std::map<std::string, bool> m_Receivers;
            std::set<std::string> m_NestedSeeds;
            std::size_t m_ParenDepth = 0;
            std::optional<std::size_t> m_DeclarationDepth;
            // Index parameters by the depth of their body. A lambda may be
            // nested in a call, a default argument or a control condition.
            std::map<std::size_t, std::map<std::string, bool>> m_Parameters;
            std::map<std::string, bool> m_ConstructorParameters;
            std::map<std::string, bool> m_RangeBindings;
            std::map<std::string, bool> m_HeaderBindings;
            Control m_Control = Control::None;
            bool m_InHeader = false;
            std::size_t m_BodyStart = std::string::npos;
            bool m_IsControlBody = false;
        };

        // The compound statement can follow attributes or a try keyword.
        // Comments and quoted attribute arguments have already been masked.
        [[nodiscard]] std::size_t BodyStart(const std::string& code, std::size_t after)
        {
            auto start = code.find_first_not_of(" \t\r\n\f\v", after);
            while (start != std::string::npos && code.compare(start, 2, "[[") == 0)
            {
                const auto end = code.find("]]", start + 2);
                if (end == std::string::npos)
                {
                    return end;
                }
                start = code.find_first_not_of(" \t\r\n\f\v", end + 2);
            }
            if (start != std::string::npos && code.compare(start, 3, "try") == 0)
            {
                const auto brace = code.find_first_not_of(" \t\r\n\f\v", start + 3);
                if (brace != std::string::npos && code[brace] == '{')
                {
                    return brace;
                }
            }
            return start;
        }

        // One statement can finish several nested, unbraced controls. An
        // else belongs to the nearest if that has not already taken one.
        void FinishStatement(std::vector<PoseScope>& scopes, std::size_t elseBody)
        {
            while (scopes.back().m_Control != Control::None)
            {
                auto& scope = scopes.back();
                if (scope.m_Control == Control::If && elseBody != std::string::npos)
                {
                    // A declaration in an unbraced then statement expires
                    // here. Header declarations still cover both branches.
                    scope.m_Receivers.clear();
                    scope.m_Control = Control::Other;
                    scope.m_BodyStart = elseBody;
                    return;
                }
                scopes.pop_back();
            }
        }

        // A seed belongs to the nearest declaration, even when the call is
        // inside a conditional. A new declaration shadows the previous binding.
        [[nodiscard]] bool SeedOrCheckPose(std::vector<PoseScope>& scopes, const std::string& receiver, bool seed)
        {
            for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope)
            {
                for (auto* bindings : { &scope->m_ConstructorParameters, &scope->m_Receivers, &scope->m_HeaderBindings })
                {
                    if (auto it = bindings->find(receiver); it != bindings->end())
                    {
                        if (!seed)
                        {
                            return it->second;
                        }
                        it->second = true;
                        return false;
                    }
                }
            }

            // For a member or fragment without a visible declaration, match
            // uses in enclosing or nested blocks, never unrelated siblings.
            // Synthetic control frames do not introduce new sibling blocks
            // for a receiver without a visible declaration.
            auto block = std::find_if(scopes.rbegin(), scopes.rend(), [](const PoseScope& scope)
                                      { return scope.m_Control == Control::None; });
            if (seed)
            {
                block->m_Receivers[receiver] = true;
                for (auto& scope : scopes)
                {
                    scope.m_NestedSeeds.insert(receiver);
                }
            }
            return !seed && block->m_NestedSeeds.contains(receiver);
        }

        void DeclareReceivers(PoseScope& scope, const std::string& names, bool structured, bool range)
        {
            // Only the top level of the actual control header declares into
            // the control frame. In particular a catch after "if (...) try"
            // has its own parameter list even at the same parenthesis depth.
            if (scope.m_ParenDepth > 0 && !(scope.m_InHeader && scope.m_ParenDepth == 1))
            {
                scope.m_Parameters[scope.m_ParenDepth - 1][names] = false;
                return;
            }
            auto& bindings = range ? scope.m_RangeBindings : scope.m_Receivers;
            if (!structured)
            {
                bindings[names] = false;
                scope.m_DeclarationDepth = scope.m_ParenDepth;
                return;
            }
            static const std::regex kName{ R"(\w+)" };
            for (std::sregex_iterator it(names.begin(), names.end(), kName), end; it != end; ++it)
            {
                bindings[it->str()] = false;
            }
        }

        void FinishParameterList(PoseScope& scope, const std::string& code, std::size_t after)
        {
            const auto params = scope.m_Parameters.find(scope.m_ParenDepth);
            if (params == scope.m_Parameters.end())
            {
                return;
            }
            const auto next = code.find_first_not_of(" \t\r\n\f\v", after);
            if (next == std::string::npos || code[next] == '>' || code[next] == ',' || code[next] == '=')
            {
                // A function type before a template delimiter or initializer has no body.
                scope.m_Parameters.erase(params);
            }
            else if (code[next] == ':' && scope.m_ParenDepth == 0)
            {
                // Parameters are visible throughout the initializer list.
                scope.m_ConstructorParameters = std::move(params->second);
                scope.m_Parameters.erase(params);
            }
        }

        [[nodiscard]] bool StartsConstructorBody(const PoseScope& scope, const std::string& code, std::size_t brace)
        {
            if (scope.m_ConstructorParameters.empty() || scope.m_ParenDepth != 0)
            {
                return false;
            }
            // A braced initializer follows a member or base name. Only the
            // body follows the final } or ), possibly with a trailing ellipsis.
            const auto previous = code.find_last_not_of(" \t\r\n\f\v.", brace - 1);
            return previous != std::string::npos && (code[previous] == '}' || code[previous] == ')');
        }

        // Recognize the simple declarations used by the two helpers' callers,
        // including auto pointers and reference parameters. No alias analysis.
        [[nodiscard]] bool OverwritesInitializedPose(const std::string& code)
        {
            if (!code.contains("InitializePlacement") && !code.contains("SetStaticTransform"))
            {
                return false;
            }
            static const std::regex kEvents{
                R"([{(),\[\]]|\b(?:InstanceData|DrawMeshCommand|auto)\b[\s*&]+(?:(?:const|volatile)\b[\s*&]+)*(\w+)\s*(?=[,):;{=(]))"
                R"(|\b(?:(\w+)\s*(?:\.|->)\s*)?(?:(InitializePlacement|SetStaticTransform)\s*(?=\()|[Tt]ransform\s*=(?!=)))"
                R"(|\b(if|for|while|switch)\s*(?:constexpr\s*)?\()"
                R"(|[};](?:\s*(?:(else\b)|(catch\b)))?)"
                R"(|\bauto\b(?:\s+(?:const|volatile)\b)*[\s&]*\[\s*(\w+(?:\s*,\s*\w+)*)\s*\]\s*(?=[:={(]))"
            };
            static const std::regex kNextDeclarator{ R"([\s*&]*(?:(?:const|volatile)\b[\s*&]+)*(\w+)\s*(?=[,;{=(]))" };
            std::vector<PoseScope> scopes(1);
            for (std::sregex_iterator it(code.begin(), code.end(), kEvents), end; it != end; ++it)
            {
                const auto& event = *it;
                const auto after = static_cast<std::size_t>(event.position() + event.length());
                const auto elseBody = event[5].matched ? BodyStart(code, after) : std::string::npos;
                if (event[4].matched)
                {
                    auto& header = scopes.emplace_back();
                    header.m_Control = event[4].str() == "if" ? Control::If : Control::Other;
                    header.m_InHeader = true;
                    header.m_ParenDepth = 1;
                    continue;
                }
                auto& scope = scopes.back();
                switch (*event[0].first)
                {
                    case '(':
                    case '[':
                        ++scope.m_ParenDepth;
                        continue;
                    case ')':
                    case ']':
                        if (scope.m_ParenDepth > 0)
                        {
                            // A parameter named in a function type has no body.
                            // Discard it when leaving its enclosing expression.
                            scope.m_Parameters.erase(scope.m_ParenDepth);
                            --scope.m_ParenDepth;
                            if (*event[0].first == ')')
                            {
                                FinishParameterList(scope, code, after);
                            }
                            if (scope.m_DeclarationDepth > scope.m_ParenDepth)
                            {
                                scope.m_DeclarationDepth.reset();
                            }
                            if (scope.m_Control != Control::None && scope.m_ParenDepth == 0 && scope.m_BodyStart == std::string::npos)
                            {
                                // The range expression still sees the outer
                                // receiver. Only the body sees the loop variable.
                                scope.m_HeaderBindings.merge(scope.m_Receivers);
                                scope.m_HeaderBindings.merge(scope.m_RangeBindings);
                                scope.m_InHeader = false;
                                scope.m_BodyStart = BodyStart(code, after);
                            }
                        }
                        continue;
                    case ',':
                    {
                        // A later argument's lambda cannot own a parameter
                        // from this argument. Keep the enclosing list intact.
                        if (scope.m_ParenDepth > 0)
                        {
                            scope.m_Parameters.erase(scope.m_ParenDepth);
                        }
                        // Only a comma at the declaration's own depth starts
                        // another declarator. Ignore arguments and subscripts.
                        std::smatch next;
                        if (scope.m_DeclarationDepth == scope.m_ParenDepth &&
                            std::regex_search(event[0].second, code.end(), next, kNextDeclarator, std::regex_constants::match_continuous))
                        {
                            scope.m_Receivers[next[1].str()] = false;
                        }
                        continue;
                    }
                    case '{':
                    {
                        PoseScope body;
                        body.m_IsControlBody = scope.m_BodyStart == after - 1;
                        if (StartsConstructorBody(scope, code, after - 1))
                        {
                            body.m_Receivers.swap(scope.m_ConstructorParameters);
                        }
                        else if (auto params = scope.m_Parameters.extract(scope.m_ParenDepth))
                        {
                            body.m_Receivers = std::move(params.mapped());
                        }
                        scopes.push_back(std::move(body));
                        continue;
                    }
                    case '}':
                        // A macro can hide a statement terminator. Never let
                        // an unfinished control consume its enclosing brace.
                        while (scopes.back().m_Control != Control::None)
                        {
                            scopes.pop_back();
                        }
                        if (scopes.size() > 1)
                        {
                            const bool endsBody = scopes.back().m_IsControlBody;
                            scopes.pop_back();
                            if (endsBody && event[6].matched)
                            {
                                // The catch parameter list precedes the next
                                // body of the same try statement.
                                scopes.back().m_BodyStart = std::string::npos;
                            }
                            else if (endsBody)
                            {
                                FinishStatement(scopes, elseBody);
                            }
                        }
                        continue;
                    case ';':
                        scope.m_DeclarationDepth.reset();
                        if (scope.m_ParenDepth == 0)
                        {
                            scope.m_Parameters.clear();
                            FinishStatement(scopes, elseBody);
                        }
                        continue;
                }
                if (event[1].matched || event[7].matched)
                {
                    const bool structured = event[7].matched;
                    DeclareReceivers(scope, event[structured ? 7 : 1].str(), structured, scope.m_InHeader && code[after] == ':');
                    continue;
                }
                const auto receiver = event[2].matched ? event[2].str() : "this";
                if (SeedOrCheckPose(scopes, receiver, event[3].matched))
                {
                    return true;
                }
            }
            return false;
        }

        // Keep the retired cache helpers out and catch direct writes to a
        // previous-frame lane, whatever the destination variable is called.
        [[nodiscard]] bool DuplicatesTransformTruth(const std::string& source, std::string_view file)
        {
            // Copying current to previous can also start a rolling history
            // update. Exclude only the two complete initialization helpers.
            auto code = StripCommentsAndLiterals(source);
            // The canonical placement record itself lives in the cull
            // input stream. Permit exactly its commit, once in GPUScene.
            if (file == kSceneSource)
            {
                static const std::regex kCommit{
                    R"(\brecord = placements\[row\];\s*record\.StableID = stableID;\s*)"
                    R"(record\.Normal = glm::transpose\(glm::inverse\(record\.Transform\)\);\s*)"
                    R"(record\.PrevTransform = previous;)"
                };
                code = std::regex_replace(code, kCommit, "", std::regex_constants::format_first_only);
            }
            else if (file == kPlacementHeader)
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
                R"(GetAndRecordPrev(?:Transform|InstanceTransforms)|(?:\.|->)\s*[Pp]rev[Tt]ransform\s*=[^=])"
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

    TEST(GPUSceneAntiDuplicationRatchet, OnlyOneCanonicalCrowdCommitIsAllowed)
    {
        const std::string commit = "record = placements[row]; record.StableID = stableID; "
                                   "record.Normal = glm::transpose(glm::inverse(record.Transform)); "
                                   "record.PrevTransform = previous;";
        EXPECT_FALSE(DuplicatesTransformTruth(commit, kSceneSource));
        EXPECT_TRUE(DuplicatesTransformTruth(commit, "CrowdRenderer.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth(commit + commit, kSceneSource));
        EXPECT_TRUE(DuplicatesTransformTruth(commit + "record.PrevTransform = next;", kSceneSource));
    }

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
        EXPECT_TRUE(DuplicatesTransformTruth("inst./* previous pose */PrevTransform = old;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("cmd->/* previous pose */prevTransform = old;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("cmd-> /* comparison */ prevTransform == old;", "Loader.cpp"));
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
    }

    TEST(GPUSceneAntiDuplicationRatchet, SeedsBelongToTheReceiverDeclaration)
    {
        EXPECT_TRUE(DuplicatesTransformTruth("{ a.InitializePlacement(); } a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("a.InitializePlacement(); { cmd->SetStaticTransform(pose); } cmd->transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a{}; { a.InitializePlacement(); } { a.Transform = next; }", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("auto* cmd = New(); if (ok) { cmd->SetStaticTransform(pose); } cmd->transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("void f(InstanceData& a) { { a.InitializePlacement(); } { a.Transform = next; } }", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); { InstanceData a; } a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (moved) a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; { InstanceData a; a.InitializePlacement(); } a.Transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); { InstanceData a; a.Transform = pose; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* cmd = New(); { auto* cmd = New(); cmd->SetStaticTransform(pose); } cmd->transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* cmd = New(); if (auto* cmd = Get()) { cmd->SetStaticTransform(pose); } cmd->transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* cmd = New(); if (auto* cmd = Get(); cmd) { cmd->SetStaticTransform(pose); } cmd->transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; { InstanceData a, b; a.InitializePlacement(); } a.Transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData b; b.InitializePlacement(); { InstanceData a, b; b.Transform = x; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* c = Get(); { auto* a = Get(x, y), *b = Get(), *c = Get(); c->SetStaticTransform(pose); } c->transform = next;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a{}, b{}; { b.InitializePlacement(); } { b.Transform = next; }", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData b; b.InitializePlacement(); { InstanceData a = Get(x, b); b.Transform = next; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; if (InstanceData a{}; ok) { a.InitializePlacement(); } a.Transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("DrawMeshCommand c; if (auto c = Get(Key{}); ok) c.SetStaticTransform(glm::mat4{}); c.transform = next;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("if (InstanceData a{}; ok) { a.InitializePlacement(); a.Transform = next; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) log(); else a->Transform = y;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) { log(); } else if (ok) { a->Transform = y; }", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) log(); else log(); a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("if (ready) a.InitializePlacement(); if (moved) a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) if (ok) log(); else log(); else a->Transform = y;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) [[likely]] { log(); } a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("void f() { InstanceData a; a.InitializePlacement(); if (ok) [[likely]] { log(); } } void g() { a.Transform = next; }", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) log(); else [[unlikely]] { log(); } a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) try { log(); } catch (...) { a->Transform = y; }", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) try { log(); } catch (...) {} a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; for (auto& a : items) { a.InitializePlacement(); } a.Transform = pose;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* cmd = New(); if (auto* cmd = Get()) cmd->SetStaticTransform(pose); cmd->transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("for (auto& inst : batch) inst.InitializePlacement(); for (auto& inst : moved) inst.Transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("void f(InstanceData& a) { a.InitializePlacement(); } void g(InstanceData& a) { a.Transform = pose; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("auto* const cmd = New(); { auto* const cmd = New(); cmd->SetStaticTransform(pose); } cmd->transform = next;", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); while (auto* const a = Get()) a->Transform = pose;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, LambdaParametersBelongToTheirBody)
    {
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if ([](InstanceData a) { return true; }(InstanceData{})) a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (test([](auto& a) { a.Transform = pose; })) log();", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("DrawMeshCommand c; run([](DrawMeshCommand c = DrawMeshCommand{}) { c.SetStaticTransform(pose); }); c.transform = next;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("if (auto* a = Get(); test([](auto* a) { a->InitializePlacement(); a->Transform = next; })) log();", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("if (auto* a = Get(); (a->InitializePlacement(), test([](auto* a) {}))) a->Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); Bind(Wrap<void(InstanceData a)>(fn), [&] { a.Transform = next; });", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); Bind(Wrap<void(InstanceData a)>(fn)) && run([&] { a.Transform = next; });", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); std::function<void(InstanceData a)> fn = [&](InstanceData b) { a.Transform = next; };", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; void f() { a.InitializePlacement(); void (*fn)(InstanceData a) = [](InstanceData b) { a.Transform = next; }; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData b; b.InitializePlacement(); std::function<void(InstanceData a)> fn = [&](InstanceData b) { b.Transform = pose; };", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); run([](InstanceData a, int n) { a.Transform = pose; });", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, ConstructorParametersSpanInitializersAndBody)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); struct S { S(InstanceData a) : m_x{a} { a.Transform = pose; } };", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); struct S { S(InstanceData a) : x{a.Transform = pose}, y(a) { a.Transform = pose; } };", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("struct S { S(InstanceData a) : x{(a.InitializePlacement(), a)}, y{a} { a.Transform = next; } };", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); struct S { S(InstanceData a) : x{a} {} void f() { a.Transform = next; } };", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("template<class... B> struct S : B... { S(InstanceData a) : B(a)... {} void f() { a.InitializePlacement(); } void g() { a.Transform = pose; } };", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, CatchParametersBelongToOneHandler)
    {
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (ok) try { throw 1; } catch (InstanceData a) {} catch (...) { a.Transform = next; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; if (ok) try {} catch (InstanceData& a) { a.InitializePlacement(); } catch (...) { a.Transform = pose; }", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("try {} catch (DrawMeshCommand& c) { c.SetStaticTransform(pose); c.transform = next; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto* a = Get()) try {} catch (InstanceData a) {} catch (...) { a->Transform = pose; } else a->Transform = pose;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, ForInitBindingsEndAfterTheLoop)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (InstanceData a{}; ok; step()) a.Transform = pose;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (auto a = Get(); ok; step()) { log(); } a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("for (auto a = Get(); (a.InitializePlacement(), ok); step()) a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (InstanceData *p = Get(), *const a = Get(); ok; step()) a->Transform = pose;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, OnlyIfHeaderBindingsExtendIntoElse)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto a = Get(); ok) log(); else a.Transform = pose;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (auto a = Get(); ok) log(); else log(); a.Transform = next;", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); if (ok) InstanceData a; else a.Transform = next;", "Tracker.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, SwitchInitBindingsCoverTheCases)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); switch (auto a = Get(); key) { default: a.Transform = pose; }", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); switch (InstanceData a{}; key) { default: break; } a.Transform = next;", "Tracker.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, StructuredBindingsDeclareEveryName)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); { auto& [key, a] = pair; a.Transform = pose; }", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("DrawMeshCommand c; if (auto [c, ok] = Get(); ok) c.SetStaticTransform(pose); c.transform = next;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("auto&& [a, b] = pair; { b.InitializePlacement(); } { b.Transform = next; }", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (auto [key, a] = Get(); ok; step()) a.Transform = pose;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, RangeBindingsStartAfterTheRangeExpression)
    {
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (auto&& [key, a] : items) a.Transform = pose;", "Loader.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (auto& a : (a.Transform = next, items)) log();", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("InstanceData a; a.InitializePlacement(); for (auto items = Get(); auto& [key, a] : items) {} a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth("InstanceData a; for (auto& [key, a] : items) a.InitializePlacement(); a.Transform = pose;", "Loader.cpp"));
    }

    TEST(GPUSceneAntiDuplicationRatchet, LiteralContentsAreNotCode)
    {
        EXPECT_TRUE(DuplicatesTransformTruth(R"(a.InitializePlacement(); log("}"); a.Transform = next;)", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth(R"(cmd->SetStaticTransform(pose); put('}'); cmd->transform = next;)", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth(R"(a.InitializePlacement(); log("\" // /* }"); a.Transform = next;)", "Tracker.cpp"));
        EXPECT_TRUE(DuplicatesTransformTruth("auto n = 1'000; a.InitializePlacement(); a.Transform = next;", "Tracker.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth(R"(InstanceData a; { InstanceData a; a.InitializePlacement(); puts("{"); } a.Transform = x;)", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth(R"(log("a.PrevTransform = old;"); /* ' */ // ")", "Loader.cpp"));
        EXPECT_FALSE(DuplicatesTransformTruth(R"(log(R"tag(" a.PrevTransform = old; } )tag");)", "Loader.cpp"));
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

    TEST(GPUSceneAntiDuplicationRatchet, VirtualPartsAndGroomCurvesStayOffTheAdapterList)
    {
        for (const auto& adapter : GPUSceneLegacyAdapters::kAdapters)
        {
            EXPECT_NE(adapter.m_File, "OloEngine/src/OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.cpp");
            EXPECT_NE(adapter.m_File, "OloEngine/src/OloEngine/Scene/Scene.cpp");
        }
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

    TEST(GPUSceneAntiDuplicationRatchet, EntityTransformCacheStaysRetired)
    {
        for (const auto& adapter : GPUSceneLegacyAdapters::kAdapters)
        {
            EXPECT_NE(adapter.m_File, "OloEngine/src/OloEngine/Renderer/Renderer3D.h");
        }
    }

    TEST(GPUSceneAntiDuplicationRatchet, ShadowDepthCannotReintroduceMotionHistory)
    {
        for (const auto& adapter : GPUSceneLegacyAdapters::kAdapters)
        {
            EXPECT_NE(adapter.m_File, "OloEngine/src/OloEngine/Renderer/Passes/ShadowRenderPass.cpp");
        }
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
