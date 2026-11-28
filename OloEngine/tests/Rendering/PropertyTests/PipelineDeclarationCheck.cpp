#include "OloEnginePCH.h"
#include "PipelineDeclarationCheck.h"

#include "TestRenderBackend.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#endif

#include <gtest/gtest.h>

#include <cstdio>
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

        class PipelineDeclarationListener : public ::testing::EmptyTestEventListener
        {
          public:
            void OnTestStart(const ::testing::TestInfo&) override
            {
                s_ExpectedThisTest = false;
                s_CountAtTestStart = Active() ? UndeclaredDrawCount() : 0u;
            }

            void OnTestEnd(const ::testing::TestInfo& info) override
            {
                if (!Active())
                    return;
                const u64 now = UndeclaredDrawCount();
                // A test may reset the backend's counters (a cold restart, a
                // measurement window): everything counted since is then new.
                const u64 added = now >= s_CountAtTestStart ? now - s_CountAtTestStart : now;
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
        return VulkanPipelineBuilder::Get().GetRequestStats().Counters.UndeclaredDraws;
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
} // namespace OloEngine::Tests::PipelineDeclarationCheck
