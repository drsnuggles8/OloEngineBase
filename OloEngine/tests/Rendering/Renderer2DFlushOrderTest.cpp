// OLO_TEST_LAYER: L1
//
// CPU-only contract tests for Renderer2D::Flush() painter's order (#2075).
// Pins that Renderer2D::Flush() issues batches in deterministic painter's order
// (Quad -> Polygon -> Circle -> Line -> Text) regardless of Shader allocation
// addresses, so reintroducing a pointer-based shader sort fails immediately.
//
// Seam note (substituted-seams-compound.md Rule 1): Renderer2D::FlushForTesting
// substitutes only the GPU draw execution inside Renderer2D::Flush() (VAO/shader
// bind, texture heap binding, vertex buffer upload, RenderCommand::Draw*). It
// does not cover GPU pixel output or blending, which are covered on OpenGL and
// Vulkan by KestrelUiThemeVisualEvidence.CapturesAllThreeSwappableThemesAt1080p.

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Renderer2D.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

namespace
{
    class StubShader final : public Shader
    {
      public:
        explicit StubShader(std::string name)
            : m_Name(std::move(name))
        {
        }

        void Bind() const override {}
        void Unbind() const override {}
        void SetInt(const std::string&, int) const override {}
        void SetIntArray(const std::string&, int*, u32) const override {}
        void SetFloat(const std::string&, f32) const override {}
        void SetFloat2(const std::string&, const glm::vec2&) const override {}
        void SetFloat3(const std::string&, const glm::vec3&) const override {}
        void SetFloat4(const std::string&, const glm::vec4&) const override {}
        void SetMat4(const std::string&, const glm::mat4&) const override {}
        [[nodiscard]] u32 GetRendererID() const override
        {
            return 0;
        }
        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return {};
        }
        [[nodiscard]] std::string GetName() const override
        {
            return m_Name;
        }
        [[nodiscard]] std::string GetFilePath() const override
        {
            return m_Name;
        }
        bool Reload() override
        {
            return false;
        }
        ShaderResourceRegistry* GetResourceRegistry() override
        {
            return nullptr;
        }
        const ShaderResourceRegistry* GetResourceRegistry() const override
        {
            return nullptr;
        }

      private:
        std::string m_Name;
    };

    std::array<Ref<Shader>, 5> MakeAddressSortedShaders()
    {
        std::array<Ref<Shader>, 5> shaders = {
            Ref<StubShader>::Create("Shader0"),
            Ref<StubShader>::Create("Shader1"),
            Ref<StubShader>::Create("Shader2"),
            Ref<StubShader>::Create("Shader3"),
            Ref<StubShader>::Create("Shader4"),
        };
        std::sort(shaders.begin(), shaders.end(), [](const Ref<Shader>& a, const Ref<Shader>& b)
                  { return std::less<const Shader*>{}(a.Raw(), b.Raw()); });
        return shaders;
    }

    std::uintptr_t Addr(const Ref<Shader>& shader)
    {
        return reinterpret_cast<std::uintptr_t>(shader.Raw());
    }
} // namespace

TEST(Renderer2DFlushOrder, QuadBatchPrecedesTextBatchWhenTextShaderAddressIsLower)
{
    const auto shaders = MakeAddressSortedShaders();

    Renderer2D::FlushTestConfig config;
    // Deliberately place TextShader at a lower address than QuadShader: a pointer
    // sort in Renderer2D::Flush() would issue Text before Quad and fail this test.
    config.TextShader = shaders[0];
    config.QuadShader = shaders[4];
    config.QuadIndexCount = 6;
    config.TextIndexCount = 6;

    ASSERT_LT(Addr(config.TextShader), Addr(config.QuadShader));

    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);

    const std::vector<Renderer2D::FlushBatchKind> expected = {
        Renderer2D::FlushBatchKind::Quad,
        Renderer2D::FlushBatchKind::Text,
    };
    EXPECT_EQ(order, expected);
}

TEST(Renderer2DFlushOrder, FullPainterOrderHoldsWhenShaderAddressesAreReversed)
{
    const auto shaders = MakeAddressSortedShaders();

    Renderer2D::FlushTestConfig config;
    config.TextShader = shaders[0];
    config.LineShader = shaders[1];
    config.CircleShader = shaders[2];
    config.PolygonShader = shaders[3];
    config.QuadShader = shaders[4];
    config.QuadIndexCount = 6;
    config.PolygonVertexCount = 3;
    config.CircleIndexCount = 6;
    config.LineVertexCount = 2;
    config.TextIndexCount = 6;

    ASSERT_LT(Addr(config.TextShader), Addr(config.LineShader));
    ASSERT_LT(Addr(config.LineShader), Addr(config.CircleShader));
    ASSERT_LT(Addr(config.CircleShader), Addr(config.PolygonShader));
    ASSERT_LT(Addr(config.PolygonShader), Addr(config.QuadShader));

    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);

    const std::vector<Renderer2D::FlushBatchKind> expected = {
        Renderer2D::FlushBatchKind::Quad,
        Renderer2D::FlushBatchKind::Polygon,
        Renderer2D::FlushBatchKind::Circle,
        Renderer2D::FlushBatchKind::Line,
        Renderer2D::FlushBatchKind::Text,
    };
    EXPECT_EQ(order, expected);
}

TEST(Renderer2DFlushOrder, FullPainterOrderHoldsWhenShaderAddressesAreForward)
{
    const auto shaders = MakeAddressSortedShaders();

    Renderer2D::FlushTestConfig config;
    config.QuadShader = shaders[0];
    config.PolygonShader = shaders[1];
    config.CircleShader = shaders[2];
    config.LineShader = shaders[3];
    config.TextShader = shaders[4];
    config.QuadIndexCount = 6;
    config.PolygonVertexCount = 3;
    config.CircleIndexCount = 6;
    config.LineVertexCount = 2;
    config.TextIndexCount = 6;

    ASSERT_LT(Addr(config.QuadShader), Addr(config.TextShader));

    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);

    const std::vector<Renderer2D::FlushBatchKind> expected = {
        Renderer2D::FlushBatchKind::Quad,
        Renderer2D::FlushBatchKind::Polygon,
        Renderer2D::FlushBatchKind::Circle,
        Renderer2D::FlushBatchKind::Line,
        Renderer2D::FlushBatchKind::Text,
    };
    EXPECT_EQ(order, expected);
}

TEST(Renderer2DFlushOrder, EmptyFlushEmitsNoBatches)
{
    Renderer2D::FlushTestConfig config;
    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);
    EXPECT_TRUE(order.empty());
}

// A UI quad drawn after a label must cover it, but one flush draws quads before text.
// OrderQuadAfterPendingText (called by UIRenderer before each quad) flushes the queued
// text first, so the quad lands in the next batch (Codex review of #2075).
TEST(Renderer2DFlushOrder, UiQuadAfterQueuedTextStartsANewBatch)
{
    const auto shaders = MakeAddressSortedShaders();

    Renderer2D::FlushTestConfig config;
    config.QuadShader = shaders[0];
    config.TextShader = shaders[4];
    config.QuadIndexCount = 6;
    config.TextIndexCount = 6;
    config.OrderQuadAfterText = true;
    u32 pendingAfter = ~0u;
    config.PendingIndicesAfter = &pendingAfter;

    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);

    const std::vector<Renderer2D::FlushBatchKind> expected = {
        Renderer2D::FlushBatchKind::Quad,
        Renderer2D::FlushBatchKind::Text,
    };
    EXPECT_EQ(order, expected) << "the queued text must be flushed before the next quad is batched";
    EXPECT_EQ(pendingAfter, 0u) << "the next quad must land in a fresh batch (StartBatch ran)";
}

TEST(Renderer2DFlushOrder, UiQuadWithNoQueuedTextKeepsTheBatch)
{
    const auto shaders = MakeAddressSortedShaders();

    Renderer2D::FlushTestConfig config;
    config.QuadShader = shaders[0];
    config.TextShader = shaders[4];
    config.QuadIndexCount = 6;
    config.OrderQuadAfterText = true;
    u32 pendingAfter = ~0u;
    config.PendingIndicesAfter = &pendingAfter;

    std::vector<Renderer2D::FlushBatchKind> order;
    Renderer2D::FlushForTesting(config, order);

    EXPECT_TRUE(order.empty()) << "quads keep batching together while no text is queued";
    EXPECT_EQ(pendingAfter, 6u) << "the queued quads stay in the open batch";
}
