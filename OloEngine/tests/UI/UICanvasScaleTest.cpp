// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// =============================================================================
// UICanvasScaleTest — the ScaleWithScreenSize contract of UILayoutSystem.
//
// A canvas in ScaleWithScreenSize mode is laid out in reference units across the
// whole viewport and scaled to pixels, so a HUD authored at 1280x720 keeps its
// proportions at 1080p and 1440p (#1753). Before this, the mode letterboxed the
// canvas rect and left every child at its authored pixel size: a 1440p HUD was
// the same number of pixels as a 720p one. No GL context; the resolved rects
// and the dropdown hit-test are the observable output.
// =============================================================================

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UIInputSystem.h"
#include "OloEngine/UI/UILayoutSystem.h"
#include "OloEngine/UI/UITextLayout.h"

#include <glm/glm.hpp>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    constexpr f32 kTolerance = 1.0e-3f;

    class UICanvasScaleTest : public ::testing::Test
    {
      protected:
        Ref<Scene> m_Scene = Scene::Create();

        Entity MakeCanvas(UICanvasScaleMode mode)
        {
            Entity canvas = m_Scene->CreateEntity("Canvas");
            auto& c = canvas.AddComponent<UICanvasComponent>();
            c.m_ScaleMode = mode;
            c.m_ReferenceResolution = { 1280.0f, 720.0f };
            auto& rt = canvas.AddComponent<UIRectTransformComponent>();
            rt.m_AnchorMin = { 0.0f, 0.0f };
            rt.m_AnchorMax = { 1.0f, 1.0f };
            rt.m_SizeDelta = { 0.0f, 0.0f };
            rt.m_Pivot = { 0.0f, 0.0f };
            return canvas;
        }

        Entity MakeChild(Entity parent, glm::vec2 anchor, glm::vec2 pivot, glm::vec2 position, glm::vec2 size)
        {
            Entity child = m_Scene->CreateEntity("Child");
            child.SetParent(parent);
            auto& rt = child.AddComponent<UIRectTransformComponent>();
            rt.m_AnchorMin = anchor;
            rt.m_AnchorMax = anchor;
            rt.m_Pivot = pivot;
            rt.m_AnchoredPosition = position;
            rt.m_SizeDelta = size;
            return child;
        }

        static void ExpectRect(Entity e, glm::vec2 position, glm::vec2 size, f32 scale)
        {
            ASSERT_TRUE(e.HasComponent<UIResolvedRectComponent>());
            const auto& r = e.GetComponent<UIResolvedRectComponent>();
            EXPECT_NEAR(r.m_Position.x, position.x, kTolerance);
            EXPECT_NEAR(r.m_Position.y, position.y, kTolerance);
            EXPECT_NEAR(r.m_Size.x, size.x, kTolerance);
            EXPECT_NEAR(r.m_Size.y, size.y, kTolerance);
            EXPECT_NEAR(r.m_Scale, scale, kTolerance);
        }
    };
} // namespace

TEST(UITextLayoutTest, NormalizedGlyphSpanMapsToUprightCanvasPixels)
{
    for (const f32 canvasScale : { 1.0f, 1.5f, 2.0f })
    {
        const f32 height = 24.0f * canvasScale;
        const auto transform = UITextLayout::GlyphTransform({ 50, 80 }, height);
        const auto top = transform * glm::vec4(0, 0.75f, 0, 1);
        const auto bottom = transform * glm::vec4(0.5f, -0.25f, 0, 1);
        EXPECT_FLOAT_EQ(top.x, 50.0f);
        EXPECT_FLOAT_EQ(top.y, 80.0f - 0.75f * height);
        EXPECT_FLOAT_EQ(bottom.y - top.y, height);
        EXPECT_FLOAT_EQ(bottom.x - top.x, height * 0.5f);
    }
}

TEST_F(UICanvasScaleTest, ContentScalesWithTheViewportAt1080pAnd1440p)
{
    // Reference 1280x720: 1080p is x1.5 and 1440p is x2 on both axes.
    Entity canvas = MakeCanvas(UICanvasScaleMode::ScaleWithScreenSize);
    Entity label = MakeChild(canvas, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 24.0f, 24.0f }, { 900.0f, 56.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 1920, 1080, glm::mat4(1.0f));
    ExpectRect(label, { 36.0f, 36.0f }, { 1350.0f, 84.0f }, 1.5f);
    ExpectRect(canvas, { 0.0f, 0.0f }, { 1920.0f, 1080.0f }, 1.5f);

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    ExpectRect(label, { 48.0f, 48.0f }, { 1800.0f, 112.0f }, 2.0f);
}

TEST_F(UICanvasScaleTest, EdgeAnchorsReachTheScreenEdgeAtAWiderAspect)
{
    // 2560x1080: the height sets the scale (1.5) and the canvas spans the full
    // width instead of a letterboxed 16:9 strip, so a top-right widget sits 10
    // units (15 px) from the real right edge.
    Entity canvas = MakeCanvas(UICanvasScaleMode::ScaleWithScreenSize);
    Entity corner = MakeChild(canvas, { 1.0f, 0.0f }, { 1.0f, 0.0f }, { -10.0f, 10.0f }, { 100.0f, 20.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1080, glm::mat4(1.0f));
    const auto& r = corner.GetComponent<UIResolvedRectComponent>();
    EXPECT_NEAR(r.m_Position.x + r.m_Size.x, 2560.0f - 15.0f, kTolerance);
    EXPECT_NEAR(r.m_Position.y, 15.0f, kTolerance);
    EXPECT_NEAR(r.m_Size.x, 150.0f, kTolerance);
}

TEST_F(UICanvasScaleTest, ConstantPixelSizeKeepsAuthoredPixels)
{
    Entity canvas = MakeCanvas(UICanvasScaleMode::ConstantPixelSize);
    Entity label = MakeChild(canvas, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 24.0f, 24.0f }, { 900.0f, 56.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    ExpectRect(label, { 24.0f, 24.0f }, { 900.0f, 56.0f }, 1.0f);
}

TEST_F(UICanvasScaleTest, OpenDropdownHitTestsTheScaledItemRows)
{
    // At scale 2 each 30-unit row is 60 px tall, and the renderer draws it so.
    // A press 150 px below the box is in row 2; an unscaled hit-test says row 5.
    Entity canvas = MakeCanvas(UICanvasScaleMode::ScaleWithScreenSize);
    Entity box = MakeChild(canvas, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f }, { 200.0f, 30.0f });
    auto& dropdown = box.AddComponent<UIDropdownComponent>();
    for (const char* label : { "A", "B", "C", "D", "E", "F" })
    {
        dropdown.m_Options.Add(UIDropdownOption{ FString(label) });
    }
    dropdown.m_ItemHeight = 30.0f;
    dropdown.m_IsOpen = true;

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    const auto& r = box.GetComponent<UIResolvedRectComponent>();
    const glm::vec2 press{ r.m_Position.x + 20.0f, r.m_Position.y + r.m_Size.y + 150.0f };
    UIInputSystem::ProcessInput(*m_Scene, press, true, true);

    EXPECT_EQ(dropdown.m_SelectedIndex, 2);
    EXPECT_FALSE(dropdown.m_IsOpen);
}

TEST_F(UICanvasScaleTest, ScrollViewClampsInCanvasUnitsAtAnyScale)
{
    // A 300-unit view over 600 units of content scrolls 300 units, whatever the
    // scale. Comparing the pixel height (600 px at scale 2) with the unit content
    // height left it no room to scroll at all.
    Entity canvas = MakeCanvas(UICanvasScaleMode::ScaleWithScreenSize);
    Entity view = MakeChild(canvas, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f }, { 200.0f, 300.0f });
    auto& scroll = view.AddComponent<UIScrollViewComponent>();
    scroll.m_ContentSize = { 200.0f, 600.0f };
    scroll.m_ScrollSpeed = 1000.0f;

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    const auto& r = view.GetComponent<UIResolvedRectComponent>();
    const glm::vec2 inside{ r.m_Position.x + 20.0f, r.m_Position.y + 20.0f };
    UIInputSystem::ProcessInput(*m_Scene, inside, false, false, 0.0f, -1.0f); // scroll down hard

    EXPECT_NEAR(scroll.m_ScrollPosition.y, 300.0f, kTolerance);
}

TEST_F(UICanvasScaleTest, ANestedCanvasKeepsItsOwnScaleMode)
{
    // A ConstantPixelSize canvas inside a scale-2 canvas: its 100x40 widget stays
    // 100x40, whichever canvas the layout visits first.
    Entity outer = MakeCanvas(UICanvasScaleMode::ScaleWithScreenSize);
    Entity inner = MakeCanvas(UICanvasScaleMode::ConstantPixelSize);
    inner.SetParent(outer);
    Entity widget = MakeChild(inner, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f }, { 100.0f, 40.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    ExpectRect(widget, { 10.0f, 10.0f }, { 100.0f, 40.0f }, 1.0f);
}

TEST_F(UICanvasScaleTest, ANestedCanvasUnderARectlessCanvasKeepsItsOwnScaleMode)
{
    // The same rule when the outer canvas has no rect transform of its own.
    Entity outer = m_Scene->CreateEntity("Rectless");
    auto& c = outer.AddComponent<UICanvasComponent>();
    c.m_ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
    c.m_ReferenceResolution = { 1280.0f, 720.0f };
    Entity inner = MakeCanvas(UICanvasScaleMode::ConstantPixelSize);
    inner.SetParent(outer);
    Entity widget = MakeChild(inner, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f }, { 100.0f, 40.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 2560, 1440, glm::mat4(1.0f));
    ExpectRect(widget, { 10.0f, 10.0f }, { 100.0f, 40.0f }, 1.0f);
}

TEST_F(UICanvasScaleTest, ANestedCanvasTakesNoGridCell)
{
    // Two columns, children [A, nested canvas, B]: B fills the second cell of the
    // first row instead of leaving a gap and starting a new row.
    Entity canvas = MakeCanvas(UICanvasScaleMode::ConstantPixelSize);
    Entity grid = MakeChild(canvas, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 400.0f, 400.0f });
    auto& layout = grid.AddComponent<UIGridLayoutComponent>();
    layout.m_CellSize = { 100.0f, 50.0f };
    layout.m_Spacing = { 0.0f, 0.0f };
    layout.m_Padding = { 0.0f, 0.0f, 0.0f, 0.0f };
    layout.m_ConstraintCount = 2;
    Entity a = MakeChild(grid, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f });
    Entity nested = MakeCanvas(UICanvasScaleMode::ConstantPixelSize);
    nested.SetParent(grid);
    Entity b = MakeChild(grid, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 10.0f });

    UILayoutSystem::ResolveLayout(*m_Scene, 1280, 720, glm::mat4(1.0f));
    ExpectRect(a, { 0.0f, 0.0f }, { 100.0f, 50.0f }, 1.0f);
    ExpectRect(b, { 100.0f, 0.0f }, { 100.0f, 50.0f }, 1.0f);
}
