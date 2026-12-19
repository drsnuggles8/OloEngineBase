// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// =============================================================================
// UIDrawOrderTest — the order Scene::RenderUIOverlay draws UI widgets in (#2077).
//
// Canvases draw by UICanvasComponent::m_SortOrder; inside a canvas a parent
// draws before its children and an earlier sibling before a later one. Before
// the fix the order was the entt handle order, so a panel created after its
// label (or given a higher UUID, which is the YAML and .scenebin save order)
// covered the label. No GL context: the collected order is the output.
// =============================================================================

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UILayoutSystem.h"

#include <glm/glm.hpp>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    class UIDrawOrderTest : public ::testing::Test
    {
      protected:
        Ref<Scene> m_Scene = Scene::Create();

        Entity MakeCanvas(const char* name, i32 sortOrder)
        {
            Entity canvas = m_Scene->CreateEntity(name);
            auto& c = canvas.AddComponent<UICanvasComponent>();
            c.m_SortOrder = sortOrder;
            auto& rt = canvas.AddComponent<UIRectTransformComponent>();
            rt.m_AnchorMin = { 0.0f, 0.0f };
            rt.m_AnchorMax = { 1.0f, 1.0f };
            rt.m_SizeDelta = { 0.0f, 0.0f };
            rt.m_Pivot = { 0.0f, 0.0f };
            return canvas;
        }

        Entity MakeWidget(const char* name)
        {
            Entity widget = m_Scene->CreateEntity(name);
            auto& rt = widget.AddComponent<UIRectTransformComponent>();
            rt.m_SizeDelta = { 10.0f, 10.0f };
            return widget;
        }

        std::vector<std::string> DrawOrder()
        {
            UILayoutSystem::ResolveLayout(*m_Scene, 1280, 720);
            TArray<entt::entity> order;
            UILayoutSystem::CollectDrawOrder(*m_Scene, order);
            std::vector<std::string> names;
            for (const entt::entity e : order)
                names.push_back(Entity{ e, m_Scene.get() }.GetComponent<TagComponent>().Tag);
            return names;
        }
    };

    TEST_F(UIDrawOrderTest, ParentDrawsBeforeChildCreatedEarlier)
    {
        // The label exists first, so it has the lower entt handle and UUID order is irrelevant.
        Entity label = MakeWidget("Label");
        Entity canvas = MakeCanvas("Canvas", 0);
        Entity panel = MakeWidget("Panel");
        panel.SetParent(canvas);
        label.SetParent(panel);

        const std::vector<std::string> expected = { "Canvas", "Panel", "Label" };
        EXPECT_EQ(DrawOrder(), expected);
    }

    TEST_F(UIDrawOrderTest, SiblingsDrawInChildrenOrderAndSubtreesStayTogether)
    {
        Entity canvas = MakeCanvas("Canvas", 0);
        Entity second = MakeWidget("Second");
        Entity first = MakeWidget("First");
        Entity firstChild = MakeWidget("First Child");
        // Parent in the order the hierarchy should draw, the reverse of creation.
        first.SetParent(canvas);
        second.SetParent(canvas);
        firstChild.SetParent(first);

        const std::vector<std::string> expected = { "Canvas", "First", "First Child", "Second" };
        EXPECT_EQ(DrawOrder(), expected);
    }

    TEST_F(UIDrawOrderTest, CanvasesDrawBySortOrderWithTheirWholeSubtree)
    {
        Entity top = MakeCanvas("Top", 5);
        Entity topChild = MakeWidget("Top Child");
        topChild.SetParent(top);
        Entity bottom = MakeCanvas("Bottom", -1);
        Entity bottomChild = MakeWidget("Bottom Child");
        bottomChild.SetParent(bottom);

        // Children of a canvas used to compare as sort order 0, splitting them from their canvas.
        const std::vector<std::string> expected = { "Bottom", "Bottom Child", "Top", "Top Child" };
        EXPECT_EQ(DrawOrder(), expected);
    }

    TEST_F(UIDrawOrderTest, NestedCanvasDrawsByItsOwnSortOrder)
    {
        Entity outer = MakeCanvas("Outer", 0);
        Entity nested = MakeCanvas("Nested", 10);
        nested.SetParent(outer);
        Entity nestedChild = MakeWidget("Nested Child");
        nestedChild.SetParent(nested);
        Entity outerChild = MakeWidget("Outer Child");
        outerChild.SetParent(outer);

        const std::vector<std::string> expected = { "Outer", "Outer Child", "Nested", "Nested Child" };
        EXPECT_EQ(DrawOrder(), expected);
    }
} // namespace
