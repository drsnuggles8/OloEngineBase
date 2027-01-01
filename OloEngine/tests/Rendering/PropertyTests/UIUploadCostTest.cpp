// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

// What a UI frame copies for its draws follows what it draws. One long text used to make every other draw of the
// frame, and of all later frames, copy as many bytes as that text has: 77 MB for 1.6 MB of vertices in a game's HUD.

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanFrameArena.h"
#endif

#include <gtest/gtest.h>

#include <string>

namespace OloEngine::Tests
{
    class UIUploadCostTest : public RendererAttachedTest
    {
      protected:
        Entity m_Canvas;

        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        Entity Widget(glm::vec2 position, glm::vec2 size)
        {
            Entity entity = GetScene().CreateEntity("Widget");
            entity.SetParent(m_Canvas);
            auto& rect = entity.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = rect.m_AnchorMax = rect.m_Pivot = glm::vec2(0);
            rect.m_AnchoredPosition = position;
            rect.m_SizeDelta = size;
            return entity;
        }

        void BuildScene() override
        {
            GetScene().CreateEntity("Camera").AddComponent<CameraComponent>().Primary = true;
            EnableRendering(640, 360);
            m_Canvas = GetScene().CreateEntity("Canvas");
            m_Canvas.AddComponent<UICanvasComponent>();
            auto& rect = m_Canvas.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = glm::vec2(0);
            rect.m_AnchorMax = glm::vec2(1);
            rect.m_SizeDelta = glm::vec2(0);
            // Panel, label, panel, label: each label is a draw of its own.
            for (int i = 0; i < 40; ++i)
            {
                const glm::vec2 position{ 10.0f, 5.0f + 8.0f * static_cast<f32>(i) };
                Widget(position, { 100, 7 }).AddComponent<UIPanelComponent>();
                Widget(position, { 100, 7 }).AddComponent<UITextComponent>().m_Text = "Lift";
            }
        }
    };

    TEST_F(UIUploadCostTest, ALongTextCostsItsOwnBytesOnce)
    {
#if OLO_WITH_VULKAN
        if (!TestRenderBackend::IsVulkanProcess())
            GTEST_SKIP() << "OpenGL uploads each batch's own bytes; run with --olo-rhi=vulkan";
        const auto copied = [&]
        {
            RunFrames(2);
            return VulkanFrameArena::Get().GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::VertexSnapshot);
        };
        const u64 before = copied();
        ASSERT_GT(before, 0u);
        constexpr u64 kGlyphs = 1000;
        Entity text = Widget({ 200, 10 }, { 400, 20 });
        text.AddComponent<UITextComponent>().m_Text = std::string(kGlyphs, 'x');
        const u64 with = copied();
        // Four vertices of 72 bytes a glyph, in one draw.
        EXPECT_GE(with - before, kGlyphs * 288u);
        EXPECT_LT(with - before, kGlyphs * 288u * 2u) << "the other draws copy the long text as well";
        GetScene().DestroyEntity(text);
        EXPECT_LT(copied(), before + kGlyphs * 288u) << "a text that is gone still costs";
#else
        GTEST_SKIP() << "built without Vulkan";
#endif
    }
} // namespace OloEngine::Tests
