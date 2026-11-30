#include "OloEnginePCH.h"
#include "PipelineDeclarationCheck.h"

#include "TestRenderBackend.h"

#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/PipelineManifest.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#include "Platform/Vulkan/VulkanPipelinePrecache.h"
#endif

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <map>

namespace OloEngine::Tests::PipelineDeclarationCheck
{
    namespace
    {
        bool s_Registered = false;
        u64 s_CountAtTestStart = 0;
        u32 s_ExpectDepth = 0;
        // Set when a ScopedExpectUndeclaredDraws was alive at any point of the
        // running test: the draws it provoked are counted after it closes too.
        bool s_ExpectedThisTest = false;
        // Shaders the running test draws with itself (ScopedTestOwnedDraws),
        // one entry per pipeline it creates that way.
        TArray<FString> s_TestOwnedShaders;
        u32 s_FailureCount = 0;

        // Test name -> what it drew undeclared, for the end-of-run list.
        std::map<std::string, std::string, std::less<>>& FailureLedger()
        {
            static std::map<std::string, std::string, std::less<>> ledger;
            return ledger;
        }

        [[nodiscard]] bool Active()
        {
#if OLO_WITH_VULKAN
            // The builder is process-wide and leaked, so it can always be
            // asked; without a device it has counted nothing.
            return TestRenderBackend::IsVulkanProcess() && VulkanDevice::Get() != nullptr;
#else
            return false;
#endif
        }

        void ClearNames()
        {
#if OLO_WITH_VULKAN
            VulkanPipelineBuilder::Get().ClearUndeclaredDraws();
#endif
        }

        // COLD PER TEST (OLO_PSO_COLD_PER_TEST=1). Every test then starts as a
        // first session does: no created pipeline, no manifest, the request
        // counters at zero. A test that draws a pipeline nobody requested
        // fails, wherever the draw is (inside a pass or outside one). Run over
        // the scene suites, this makes each of them the cold-start cell of the
        // content it renders: water, terrain, voxels, grooms, skinned meshes,
        // every post effect. Hardware only: a software device compiles every
        // pipeline again at its first draw after each restart.
        [[nodiscard]] bool ColdPerTest()
        {
#if OLO_WITH_VULKAN
            static const bool s_Enabled = []
            {
                const char* value = std::getenv("OLO_PSO_COLD_PER_TEST");
                if (value == nullptr || value[0] == '\0' || value[0] == '0')
                    return false;
                const VulkanDevice* device = VulkanDevice::Get();
                if (device != nullptr && VulkanCapabilities::Evaluate(device->GetPhysicalDevice()).IsSoftware)
                {
                    std::printf("[ PIPELINE DECLARATIONS ] OLO_PSO_COLD_PER_TEST ignored on a software Vulkan device: "
                                "each restart would recompile every pipeline at its first draw\n");
                    return false;
                }
                std::printf("[ PIPELINE DECLARATIONS ] OLO_PSO_COLD_PER_TEST: every test starts with no pipeline and "
                            "no manifest, and fails on a never-requested one\n");
                return true;
            }();
            return s_Enabled;
#else
            return false;
#endif
        }
        bool s_RestartedColdForThisTest = false;
        // The bake set the listener publishes for a cold test, under its own
        // name; retired when the test ends.
        bool s_PublishedBakeSet = false;
        constexpr u64 kListenerSource = 0x504950454C4953ull; // "PIPELIS"

        class PipelineDeclarationListener : public ::testing::EmptyTestEventListener
        {
          public:
            void OnTestStart(const ::testing::TestInfo&) override
            {
                s_ExpectedThisTest = false;
                s_TestOwnedShaders.Empty();
                s_RestartedColdForThisTest = false;
                s_CountAtTestStart = Active() ? UndeclaredDrawCount() : 0u;
#if OLO_WITH_VULKAN
                // Active() needs the device, which the first scene test of the
                // process brings up: the mode starts with the test after it.
                if (Active() && ColdPerTest())
                {
                    (void)VulkanPipelinePrecache::Get().RestartColdForTesting(PipelineManifest{});
                    s_RestartedColdForThisTest = true;
                    // A new session forgets what was declared, and a new
                    // process is told the bake set at start-up
                    // (Renderer3D::Init), before any scene exists. Tell this
                    // one the same, or a scene that bakes its sky before its
                    // first frame is judged against a start-up this process
                    // is no longer in. The frame graph needs no such help: it
                    // publishes at the start of every Execute. Published under
                    // the listener's own name and retired when the test ends;
                    // nothing is compiled and no renderer state advances.
                    if (Renderer3D::HasInitialized())
                    {
                        TArray<PipelineDrawDeclaration> bakes;
                        Renderer3D::AppendBakeDeclarations(bakes);
                        const std::span<const PipelineDrawDeclaration> draws(bakes.GetData(), static_cast<sizet>(bakes.Num()));
                        RenderCommand::PublishDeclaredDraws(kListenerSource, draws, HashDrawDeclarations(draws));
                        s_PublishedBakeSet = true;
                    }
                }
#endif
            }

            void OnTestEnd(const ::testing::TestInfo& info) override
            {
                if (!Active())
                    return;
                if (s_PublishedBakeSet)
                {
                    RenderCommand::RetireDeclaredDraws(kListenerSource);
                    s_PublishedBakeSet = false;
                }
                ReportNeverRequested(info);
                // A total nothing resets (not the request counters, which a
                // cold restart or a measurement window zeroes mid-test).
                const u64 added = UndeclaredDrawCount() - s_CountAtTestStart;
                if (added == 0)
                    return;
                const TArray<PipelineUndeclaredDraw> draws = UndeclaredDraws();
                ClearNames();
                if (s_ExpectedThisTest)
                    return;

                ++s_FailureCount;
                const std::string detail = Describe(draws);
                const std::string name = std::string(info.test_suite_name()) + "." + info.name();
                FailureLedger()[name] = detail;
                const char* const file = info.file() != nullptr ? info.file() : __FILE__;
                const int line = info.file() != nullptr ? info.line() : __LINE__;
                ADD_FAILURE_AT(file, line)
                    << added << " draw(s) inside a render-graph pass used a pipeline no pass declared (issue #1669):\n"
                    << detail
                    << "\nEach named pass must declare that shader for those targets in its Setup(): "
                       "builder.DeclareDraw(target, shader) for a shader the pass owns, "
                       "builder.DeclareContentDraws(target, lane) for whatever content submits to a render stream "
                       "(OloEngine/Renderer/PipelineDrawDeclaration.h). An undeclared pipeline is created at its "
                       "first draw on every machine with no history of it.";
            }

            // Cold-per-test mode: what this test drew that nobody requested.
            static void ReportNeverRequested(const ::testing::TestInfo& info)
            {
#if OLO_WITH_VULKAN
                // A test that expects undeclared draws provokes misses on
                // purpose; one that restarts cold itself is judged by its own
                // assertions on the same counters.
                if (!s_RestartedColdForThisTest || s_ExpectedThisTest)
                    return;
                const auto& builder = VulkanPipelineBuilder::Get();
                const u64 neverRequested = builder.GetRequestStats().Counters.NeverRequested;
                if (neverRequested == 0)
                    return;
                // A test-owned draw accounts for ONE pipeline of that shader's
                // name. A second one is the engine's (the name is all a miss
                // carries, and a test may borrow an engine shader's source).
                TArray<FString> owned = s_TestOwnedShaders;
                std::string names;
                u64 unexplained = 0;
                for (const FString& shader : builder.GetNeverRequestedShaders())
                {
                    if (const i32 index = owned.Find(shader); index != INDEX_NONE)
                    {
                        owned.RemoveAtSwap(index);
                        continue;
                    }
                    ++unexplained;
                    names += "    ";
                    names += shader.ToView();
                    names += '\n';
                }
                // The builder keeps the first names only; past that every
                // further miss is unexplained by definition.
                const u64 named = static_cast<u64>(builder.GetNeverRequestedShaders().Num());
                if (neverRequested > named)
                    unexplained += neverRequested - named;
                if (unexplained == 0)
                    return;
                const char* const file = info.file() != nullptr ? info.file() : __FILE__;
                const int line = info.file() != nullptr ? info.line() : __LINE__;
                ADD_FAILURE_AT(file, line)
                    << unexplained << " draw(s) in a cold session with no manifest created a pipeline nobody "
                    << "requested (issue #1669):\n"
                    << names
                    << "A draw inside a render-graph pass is declared in that pass's Setup(); a system that draws "
                       "outside the frame graph declares in Renderer3D::AppendBakeDeclarations; content is noted "
                       "where it is submitted (docs/agent-rules/pso-pass-declarations.md).";
#else
                (void)info;
#endif
            }

            void OnTestProgramEnd(const ::testing::UnitTest&) override
            {
                const auto& ledger = FailureLedger();
                if (ledger.empty())
                    return;
                std::printf("\n[ PIPELINE DECLARATIONS ] %zu test(s) drew a pipeline no pass declared (each one "
                            "FAILED):\n",
                            ledger.size());
                for (const auto& [name, detail] : ledger)
                    std::printf("[ PIPELINE DECLARATIONS ]   %s:\n%s\n", name.c_str(), detail.c_str());
                std::fflush(stdout);
            }
        };
    } // namespace

    u64 UndeclaredDrawCount()
    {
#if OLO_WITH_VULKAN
        if (!TestRenderBackend::IsVulkanProcess())
            return 0;
        return VulkanPipelineBuilder::Get().GetUndeclaredDrawTotal();
#else
        return 0;
#endif
    }

    TArray<PipelineUndeclaredDraw> UndeclaredDraws()
    {
#if OLO_WITH_VULKAN
        if (TestRenderBackend::IsVulkanProcess())
            return VulkanPipelineBuilder::Get().GetUndeclaredDraws();
#endif
        return {};
    }

    std::string Describe(const TArray<PipelineUndeclaredDraw>& draws)
    {
        std::string text;
        for (const PipelineUndeclaredDraw& draw : draws)
        {
            text += "    pass '";
            text += draw.Pass.ToView();
            text += "' drew '";
            text += draw.Shader.ToView();
            text += "' into ";
            text += draw.Targets.ToView();
            text += '\n';
        }
        if (draws.IsEmpty())
            text = "    (the backend kept no names: its list was full before this test)\n";
        return text;
    }

    void RegisterListener()
    {
        if (s_Registered)
            return;
        s_Registered = true;
        ::testing::UnitTest::GetInstance()->listeners().Append(new PipelineDeclarationListener());
    }

    u32 FailureCount()
    {
        return s_FailureCount;
    }

    ScopedExpectUndeclaredDraws::ScopedExpectUndeclaredDraws()
    {
        ++s_ExpectDepth;
        s_ExpectedThisTest = true;
    }

    ScopedExpectUndeclaredDraws::~ScopedExpectUndeclaredDraws()
    {
        if (s_ExpectDepth > 0)
            --s_ExpectDepth;
    }

    ScopedTestOwnedDraws::ScopedTestOwnedDraws(const std::initializer_list<const char*> shaderNames)
    {
        for (const char* name : shaderNames)
            s_TestOwnedShaders.Add(FString(name));
    }
} // namespace OloEngine::Tests::PipelineDeclarationCheck
