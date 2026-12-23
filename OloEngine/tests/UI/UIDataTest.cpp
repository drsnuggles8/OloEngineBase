// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include "GameModule/GameModuleTestModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/UI/UIDataLayer.h"
#include "OloEngine/UI/UIInputSystem.h"
#include "OloEngine/UI/UINavigationSystem.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Scripting/Lua/LuaScriptGlue.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Renderer/Water/WaterRainRippleSystem.h"
#include "OloEngine/Renderer/Water/WaterSpraySystem.h"
#include "OloEngine/Renderer/Water/WaterWakeSystem.h"
#include "TestTempDir.h"
#include "TestPaths.h"
#include <gtest/gtest.h>
#include <sol/sol.hpp>
#include <fstream>
#include <limits>

namespace OloEngine::Tests
{
    class UIDataTest : public ::testing::Test
    {
      protected:
        GameModuleHost::ScopedModuleForTesting m_Module{ kTestGameModule, &RegisterTestGameModule };
        Ref<Scene> m_Scene;

        void SetUp() override
        {
            WaterDisturbanceSystem::Reset();
            WaterWakeSystem::Reset();
            WaterRainRippleSystem::Reset();
            WaterSpraySystem::Reset();
            m_Scene = Scene::Create();
        }

        void Publish(u32 count, f32 delta = 0.0f)
        {
            auto writer = m_Scene->GetGameState().Views.BeginPublish(kTestGameView, count);
            ASSERT_TRUE(writer.IsValid());
            const auto ids = writer.Column<u64>("EntityId");
            const auto totals = writer.Column<f32>("Total");
            for (u32 i = 0; i < count; ++i)
            {
                ids[i] = 100 + i;
                totals[i] = static_cast<f32>(i / 2) + delta;
            }
        }

        Entity Widget()
        {
            auto entity = m_Scene->CreateEntity("View");
            auto& data = entity.AddComponent<UIDataComponent>();
            data.m_Source = kTestGameView;
            data.m_Columns = "Total";
            data.m_KeyColumn = "EntityId";
            data.m_RowHeight = 20;
            auto& rect = entity.AddComponent<UIResolvedRectComponent>();
            rect.m_Size = { 600, 240 };
            rect.m_Scale = 2.0f;
            return entity;
        }
    };

    TEST_F(UIDataTest, PreviewPreservesAuthoredValuesThroughSaveAndFirstRuntimeUpdate)
    {
        auto clock = Widget();
        auto& binding = clock.GetComponent<UIDataComponent>();
        binding.m_Source.clear();
        binding.m_Property = "Caption";
        clock.AddComponent<UITextComponent>().m_Text = "Network";
        auto progress = Widget();
        progress.AddComponent<UIProgressBarComponent>().m_Value = 0.75f;
        auto list = Widget();
        auto& scroll = list.AddComponent<UIScrollViewComponent>();
        scroll.m_ContentSize.y = 700;
        scroll.m_ScrollPosition.y = 107;

        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene, UIDataLayer::Pass::Preview);
        ASSERT_NE(ui.Find(clock), nullptr);
        EXPECT_EQ(clock.GetComponent<UITextComponent>().m_Text, "Network");
        EXPECT_FLOAT_EQ(progress.GetComponent<UIProgressBarComponent>().m_Value, 0.75f);
        EXPECT_FLOAT_EQ(scroll.m_ContentSize.y, 700.0f);
        EXPECT_FLOAT_EQ(scroll.m_ScrollPosition.y, 107.0f);
        clock.GetComponent<UITextComponent>().m_Text = "Edited";
        Publish(200, 0.5f);
        ui.Update(*m_Scene, UIDataLayer::Pass::Preview);
        const auto file = TempFile("Preview.olo");
        ASSERT_TRUE(SceneSerializer(m_Scene).Serialize(file));
        auto loaded = Scene::Create();
        ASSERT_TRUE(SceneSerializer(loaded).Deserialize(file));
        EXPECT_EQ(loaded->GetEntityByUUID(clock.GetUUID()).GetComponent<UITextComponent>().m_Text, "Edited");
        EXPECT_FLOAT_EQ(loaded->GetEntityByUUID(progress.GetUUID()).GetComponent<UIProgressBarComponent>().m_Value, 0.75f);
        const auto& saved = loaded->GetEntityByUUID(list.GetUUID()).GetComponent<UIScrollViewComponent>();
        EXPECT_FLOAT_EQ(saved.m_ContentSize.y, 700.0f);
        EXPECT_FLOAT_EQ(saved.m_ScrollPosition.y, 107.0f);

        EXPECT_EQ(ui.Update(*m_Scene), 3u);
        EXPECT_TRUE(clock.GetComponent<UITextComponent>().m_Text.empty());
        EXPECT_FLOAT_EQ(progress.GetComponent<UIProgressBarComponent>().m_Value, 0.5f);
        EXPECT_FLOAT_EQ(scroll.m_ContentSize.y, 4000.0f);
        EXPECT_FLOAT_EQ(scroll.m_ScrollPosition.y, 107.0f);
    }

    TEST_F(UIDataTest, NonFiniteRowsSortLastByKeyInBothDirections)
    {
        struct Cleanup
        {
            ~Cleanup()
            {
                LocalizationManager::ResetForTesting();
            }
        } cleanup;
        LocalizationManager::ResetForTesting();
        const auto en = TempFile("en.ololocale");
        std::ofstream(en) << "locale: en\nname: English\nstrings:\n  waiting: 'Waiting {value}'\n";
        ASSERT_TRUE(LocalizationManager::LoadLocale(en));
        ASSERT_TRUE(LocalizationManager::SetCurrentLocale("en"));
        auto list = Widget();
        list.AddComponent<UIScrollViewComponent>();
        auto& data = list.GetComponent<UIDataComponent>();
        data.m_SortColumn = 0;
        data.m_FormatKey = "waiting";
        {
            auto writer = m_Scene->GetGameState().Views.BeginPublish(kTestGameView, 5);
            ASSERT_TRUE(writer.IsValid());
            auto keys = writer.Column<u64>("EntityId");
            auto values = writer.Column<f32>("Total");
            keys[0] = 3;
            keys[1] = 2;
            keys[2] = 1;
            keys[3] = 4;
            keys[4] = 5;
            values[0] = -std::numeric_limits<f32>::infinity();
            values[1] = std::numeric_limits<f32>::quiet_NaN();
            values[2] = std::numeric_limits<f32>::infinity();
            values[3] = -3.0f;
            values[4] = 0.0f;
        }
        auto& ui = m_Scene->GetUIData();
        for (bool descending : { false, true })
        {
            data.m_Descending = descending;
            ui.Update(*m_Scene);
            const auto* state = ui.Find(list);
            ASSERT_NE(state, nullptr);
            ASSERT_EQ(state->Rows.Num(), 5);
            EXPECT_EQ(state->Rows[0].Key, descending ? 5u : 4u);
            EXPECT_EQ(state->Rows[1].Key, descending ? 4u : 5u);
            EXPECT_EQ(state->Rows[2].Key, 1u);
            EXPECT_EQ(state->Rows[3].Key, 2u);
            EXPECT_EQ(state->Rows[4].Key, 3u);
            ASSERT_EQ(state->Cells.Num(), 5);
            EXPECT_EQ(state->Cells[descending ? 0 : 1].ToView(), "Waiting 0");
            EXPECT_EQ(state->Cells[descending ? 1 : 0].ToView(), "Waiting -3");
            for (i32 i = 2; i < 5; ++i)
                EXPECT_TRUE(state->Cells[i].ToView().empty());
        }
    }

    TEST_F(UIDataTest, PublishedValuesOnlyRefreshOnChangeAndDropOnRestore)
    {
        auto hud = Widget();
        auto& bar = hud.AddComponent<UIProgressBarComponent>();
        auto& ui = m_Scene->GetUIData();
        Publish(200, 0.25f);
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.25f);
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        Publish(200, 0.75f);
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.75f);
        hud.GetComponent<UIDataComponent>().m_Columns = "Missing";
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.0f);
        hud.GetComponent<UIDataComponent>().m_Columns = "Total";
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.75f);
        auto& game = m_Scene->GetGameState();
        EXPECT_EQ(game.Views.GetVersion(kTestGameView), 2u);
        EXPECT_EQ(game.Commands.GetPendingCount(), 0u);
        game.Views.Clear();
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.0f);
    }

    TEST_F(UIDataTest, VirtualRowsRecycleAndKeepSelectionByKey)
    {
        auto table = Widget();
        auto& scroll = table.AddComponent<UIScrollViewComponent>();
        auto& data = table.GetComponent<UIDataComponent>();
        data.m_Columns = "EntityId,Total";
        data.m_Tooltip = "Record {key}";
        auto& ui = m_Scene->GetUIData();
        Publish(200);
        ui.Update(*m_Scene);
        const auto* state = ui.Find(table);
        ASSERT_NE(state, nullptr);
        ASSERT_EQ(state->Window.Count, 5u);
        EXPECT_EQ(state->Rows[0].Key, 100u);
        const auto* pool = state->Rows.GetData();
        UIInputSystem::ProcessInput(*m_Scene, { 15, 50 }, true, true);
        EXPECT_EQ(state->Selected, 100u);
        scroll.m_ScrollPosition.y = 2000;
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Rows[0].Key, 200u);
        EXPECT_EQ(state->Selected, 100u);
        scroll.m_ScrollPosition.y = 9000;
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Rows[4].Key, 299u);
        EXPECT_EQ(state->Rows.GetData(), pool);
        scroll.m_ScrollPosition.y = 0;
        data.m_SortColumn = 1;
        data.m_Descending = true;
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Rows[0].Key, 298u);
        EXPECT_EQ(state->Rows[1].Key, 299u);
        Publish(200, 7);
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Rows[0].Key, 298u);
        EXPECT_EQ(state->Rows.GetData(), pool);
        EXPECT_EQ(state->Selected, 100u);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(kTestGameView, "EntityId").front(), 100u);
        UIInputSystem::ProcessInput(*m_Scene, { 451, 15 }, true, true);
        EXPECT_FALSE(data.m_Descending);
        EXPECT_EQ(state->Rows[0].Key, 100u);
        data.m_Columns = "EntityId";
        data.m_SortColumn = -1;
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Window.Count, 6u);
        Publish(2);
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Window.Count, 2u);
        Publish(0);
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Window.Count, 0u);
        EXPECT_FALSE(state->Selected);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);
        m_Scene->DestroyEntity(table);
        ui.Update(*m_Scene);
        EXPECT_EQ(ui.Size(), 0u);
    }

    TEST_F(UIDataTest, AuthoredFieldsRoundTripWithoutRetainingTransientRows)
    {
        auto list = Widget();
        list.AddComponent<UIScrollViewComponent>();
        auto& data = list.GetComponent<UIDataComponent>();
        data.m_Theme = AssetHandle(1000234);
        data.m_Style = "Transit";
        data.m_SortColumn = 0;
        data.m_Descending = true;
        data.m_FormatKey = "route";
        data.m_Tooltip = "Route {key}";
        const auto id = list.GetUUID();
        const auto authored = data;
        Publish(200);
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        ASSERT_EQ(ui.Size(), 1u);
        const auto file = TempFile("UIData.olo");
        ASSERT_TRUE(SceneSerializer(m_Scene).Serialize(file));
        for (int pass = 0; pass < 2; ++pass)
        {
            auto loaded = Scene::Create();
            ASSERT_TRUE(SceneSerializer(loaded).Deserialize(file));
            EXPECT_EQ(loaded->GetEntityByUUID(id).GetComponent<UIDataComponent>(), authored);
            EXPECT_EQ(loaded->GetUIData().Size(), 0u);
            ASSERT_TRUE(std::filesystem::is_regular_file(std::filesystem::path(file).concat(".scenebin")));
        }
        auto copy = Scene::Copy(m_Scene);
        ASSERT_TRUE(copy);
        EXPECT_EQ(copy->GetEntityByUUID(id).GetComponent<UIDataComponent>(), authored);
        EXPECT_EQ(copy->GetUIData().Size(), 0u);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        data.m_Style = "Wrong";
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        EXPECT_EQ(ui.Size(), 0u);
        auto restored = m_Scene->GetEntityByUUID(id);
        ASSERT_TRUE(restored.HasComponent<UIDataComponent>());
        EXPECT_EQ(restored.GetComponent<UIDataComponent>(), authored);
        restored.AddOrReplaceComponent<UIResolvedRectComponent>().m_Size = { 300, 200 };
        Publish(10);
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        EXPECT_EQ(ui.Size(), 1u);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);
    }

    TEST_F(UIDataTest, LuaSelectsNativeColumnsAndFormattedRowsFollowLocale)
    {
        struct Cleanup
        {
            ~Cleanup()
            {
                LocalizationManager::ResetForTesting();
            }
        } cleanup;
        LocalizationManager::ResetForTesting();
        const auto en = TempFile("en.ololocale");
        const auto de = TempFile("de.ololocale");
        std::ofstream(en) << "locale: en\nname: English\nstrings:\n  route: 'Route {value}'\n  tip: 'Route {key}'\n";
        std::ofstream(de) << "locale: de\nname: Deutsch\nstrings:\n  route: 'Linie {value}'\n  tip: 'Linie {key}'\n";
        ASSERT_TRUE(LocalizationManager::LoadLocale(en));
        ASSERT_TRUE(LocalizationManager::LoadLocale(de));
        ASSERT_TRUE(LocalizationManager::SetCurrentLocale("en"));
        auto list = Widget();
        list.AddComponent<UIScrollViewComponent>();
        sol::state lua;
        lua.open_libraries(sol::lib::base);
        LuaScriptGlue::RegisterAllTypes(lua);
        lua["data"] = &list.GetComponent<UIDataComponent>();
        lua.script(R"(
            data.source = "TestGame.Counters"
            data.keyColumn = "EntityId"
            data.columns = "EntityId"
            data.formatKey = "route"
            data.sortColumn = 0
            data.descending = true
            data.tooltip = "Route {key}"
            data.style = "Line"
            data.theme = 111
            assert(data.theme == 111)
        )");
        Publish(200);
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        const auto* state = ui.Find(list);
        ASSERT_NE(state, nullptr);
        ASSERT_GT(state->Cells.Num(), 0);
        EXPECT_EQ(state->Cells[0].ToView(), "Route 299");
        UITooltip tip;
        EXPECT_EQ(tip.Resolve("@tip", 299).m_Text, "Route 299");
        EXPECT_EQ(tip.Resolve("@tip", 298).m_Text, "Route 298");
        ASSERT_TRUE(LocalizationManager::SetCurrentLocale("de"));
        EXPECT_EQ(tip.Resolve("@tip", 298).m_Text, "Linie 298");
        EXPECT_EQ(tip.Resolve("Stop {key}", 298).m_Text, "Stop 298");
        EXPECT_EQ(tip.Resolve("Stop {key}", std::nullopt).m_Text, "Stop ");
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_EQ(state->Cells[0].ToView(), "Linie 299");
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetVersion(kTestGameView), 1u);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);
    }

    TEST_F(UIDataTest, DuplicateKeysAndClippedHitsNeverSelectAStaleSlot)
    {
        auto list = Widget();
        list.AddComponent<UIScrollViewComponent>();
        Publish(200);
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        const auto* state = ui.Find(list);
        ASSERT_NE(state, nullptr);
        UIInputSystem::ProcessInput(*m_Scene, { 10, 240 }, true, true);
        EXPECT_FALSE(state->Selected);
        UIInputSystem::ProcessInput(*m_Scene, { 10, 239 }, true, true);
        EXPECT_EQ(state->Selected, 105u);
        EXPECT_EQ(state->Hovered, 105u);
        ui.Dismiss();
        EXPECT_TRUE(state->Dismissed);
        UIInputSystem::ProcessInput(*m_Scene, { 10, 242 }, false, false);
        EXPECT_FALSE(state->Hovered);
        EXPECT_FALSE(state->Dismissed);
        {
            auto writer = m_Scene->GetGameState().Views.BeginPublish(kTestGameView, 2);
            const auto keys = writer.Column<u64>("EntityId");
            keys[0] = keys[1] = 105;
        }
        ui.Update(*m_Scene);
        EXPECT_FALSE(state->Selected);
        EXPECT_EQ(state->Window.Count, 0u);
    }

    TEST_F(UIDataTest, NestedViewportClipsPointerAndKeyboardTracksTheRecordAcrossSort)
    {
        auto parent = m_Scene->CreateEntity("Outer");
        parent.AddComponent<UIScrollViewComponent>();
        parent.AddComponent<UIResolvedRectComponent>().m_Size = { 100, 100 };
        auto list = Widget();
        list.SetParent(parent);
        auto& scroll = list.AddComponent<UIScrollViewComponent>();
        Publish(200);
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        const auto* state = ui.Find(list);
        ASSERT_NE(state, nullptr);
        UIInputSystem::ProcessInput(*m_Scene, { 30, 101 }, true, true, 0, -1);
        EXPECT_FALSE(state->Selected);
        EXPECT_FALSE(state->PointerOver);
        EXPECT_FLOAT_EQ(scroll.m_ScrollPosition.y, 0.0f);
        UIInputSystem::ProcessInput(*m_Scene, { 30, 61 }, true, true);
        EXPECT_EQ(state->Selected, 101u);
        UINavInput down;
        down.NavDown = true;
        UINavigationSystem::Update(*m_Scene, down);
        EXPECT_EQ(state->Selected, 102u);
        auto& data = list.GetComponent<UIDataComponent>();
        data.m_SortColumn = 0;
        data.m_Descending = true;
        ui.Update(*m_Scene);
        EXPECT_EQ(state->Selected, 102u);
        UINavigationSystem::Update(*m_Scene, down);
        EXPECT_EQ(state->Selected, 103u);
        EXPECT_GT(scroll.m_ScrollPosition.y, 0.0f);
        EXPECT_TRUE(state->Visible());
        list.GetComponent<UIResolvedRectComponent>().m_Position.y = 100;
        ui.Update(*m_Scene);
        EXPECT_FALSE(state->Visible());
        EXPECT_EQ(state->Selected, 103u);
    }

    TEST_F(UIDataTest, ClippedControlsPassPressesThroughToVisibleWidgets)
    {
        auto viewport = m_Scene->CreateEntity("Viewport");
        viewport.AddComponent<UIScrollViewComponent>();
        viewport.AddComponent<UIResolvedRectComponent>().m_Size = { 100, 100 };
        auto control = [&](f32 x)
        {
            auto entity = Widget();
            entity.SetParent(viewport);
            auto& rect = entity.GetComponent<UIResolvedRectComponent>();
            rect.m_Position = { x, 90 };
            rect.m_Size = { 20, 40 };
            return entity;
        };
        auto box = control(0);
        auto& checkbox = box.AddComponent<UICheckboxComponent>();
        auto& toggle = control(25).AddComponent<UIToggleComponent>();
        auto& button = control(50).AddComponent<UIButtonComponent>();
        auto track = control(75);
        auto& slider = track.AddComponent<UISliderComponent>();
        auto behind = m_Scene->CreateEntity("Unbound field");
        behind.AddComponent<UIResolvedRectComponent>().m_Size = { 100, 150 };
        auto& field = behind.AddComponent<UIInputFieldComponent>();
        m_Scene->GetUIData().Update(*m_Scene);
        for (f32 x : { 5.0f, 30.0f, 55.0f, 80.0f })
        {
            UIInputSystem::ProcessInput(*m_Scene, { x, 100 }, true, true);
            EXPECT_TRUE(field.m_IsFocused);
            UIInputSystem::ProcessInput(*m_Scene, { x, 100 }, false, false);
        }
        EXPECT_FALSE(checkbox.m_IsChecked);
        EXPECT_FALSE(toggle.m_IsOn);
        EXPECT_EQ(button.m_State, UIButtonState::Normal);
        EXPECT_FALSE(slider.m_IsDragging);
        for (f32 x : { 5.0f, 30.0f, 55.0f, 80.0f })
        {
            UIInputSystem::ProcessInput(*m_Scene, { x, 95 }, true, true);
            EXPECT_FALSE(field.m_IsFocused);
            UIInputSystem::ProcessInput(*m_Scene, { x, 95 }, false, false);
        }
        EXPECT_TRUE(checkbox.m_IsChecked);
        EXPECT_TRUE(toggle.m_IsOn);
        UIInputSystem::ProcessInput(*m_Scene, { 80, 95 }, true, true);
        ASSERT_TRUE(slider.m_IsDragging);
        const f32 value = slider.m_Value;
        track.GetComponent<UIResolvedRectComponent>().m_Position.y = 110;
        m_Scene->GetUIData().Update(*m_Scene);
        UIInputSystem::ProcessInput(*m_Scene, { 90, 115 }, true, false);
        EXPECT_FALSE(slider.m_IsDragging);
        EXPECT_FLOAT_EQ(slider.m_Value, value);

        m_Scene->GetUINavigation().SetFocus(box.GetUUID());
        box.GetComponent<UIResolvedRectComponent>().m_Position.y = 110;
        m_Scene->GetUIData().Update(*m_Scene);
        UINavInput activate;
        activate.Activate = true;
        UINavigationSystem::Update(*m_Scene, activate);
        EXPECT_FALSE(m_Scene->GetUINavigation().HasFocus());
        EXPECT_TRUE(checkbox.m_IsChecked);
    }

    TEST_F(UIDataTest, InputFieldLosesFocusBeforeTypingWhenScrolledOut)
    {
        auto viewport = m_Scene->CreateEntity("Viewport");
        viewport.AddComponent<UIScrollViewComponent>();
        viewport.AddComponent<UIResolvedRectComponent>().m_Size = { 100, 100 };
        auto widget = Widget();
        widget.SetParent(viewport);
        auto& field = widget.AddComponent<UIInputFieldComponent>();
        auto& rect = widget.GetComponent<UIResolvedRectComponent>();
        rect.m_Position.y = 90;
        m_Scene->GetUIData().Update(*m_Scene);
        UIKeyboardInput keyboard;
        keyboard.m_TypedCharacters.Add('x');
        auto type = [&](f32 y, bool press)
        {
            UIInputSystem::ProcessInput(*m_Scene, { 10, y }, press, press, 0, 0, keyboard);
        };
        type(100, true);
        EXPECT_FALSE(field.m_IsFocused);
        EXPECT_TRUE(field.m_Text.empty());
        type(95, true);
        EXPECT_TRUE(field.m_IsFocused);
        EXPECT_EQ(field.m_Text, "x");
        rect.m_Position.y = 120;
        m_Scene->GetUIData().Update(*m_Scene);
        type(125, false);
        EXPECT_FALSE(field.m_IsFocused);
        type(125, true);
        EXPECT_FALSE(field.m_IsFocused);
        EXPECT_EQ(field.m_Text, "x");
    }

    TEST_F(UIDataTest, DropdownOptionsUseTheIntersectionOfAncestorViewports)
    {
        auto outer = m_Scene->CreateEntity("Outer");
        outer.AddComponent<UIScrollViewComponent>();
        outer.AddComponent<UIResolvedRectComponent>().m_Size = { 100, 90 };
        auto inner = m_Scene->CreateEntity("Inner");
        inner.SetParent(outer);
        inner.AddComponent<UIScrollViewComponent>();
        inner.AddComponent<UIResolvedRectComponent>().m_Size = { 80, 150 };
        auto widget = Widget();
        widget.SetParent(inner);
        widget.GetComponent<UIResolvedRectComponent>().m_Size = { 120, 40 };
        auto& menu = widget.AddComponent<UIDropdownComponent>();
        menu.m_Options.SetNum(2);
        menu.m_ItemHeight = 20;
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        const auto* state = ui.Find(widget);
        ASSERT_NE(state, nullptr);
        EXPECT_FLOAT_EQ(state->Max.y, 40);
        EXPECT_FLOAT_EQ(state->ScrollBottom, 90);
        for (auto point : { glm::vec2(80, 85), glm::vec2(20, 90), glm::vec2(20, 85) })
        {
            UIInputSystem::ProcessInput(*m_Scene, { 10, 10 }, true, true);
            ASSERT_TRUE(menu.m_IsOpen);
            EXPECT_EQ(menu.m_SelectedIndex, -1);
            UIInputSystem::ProcessInput(*m_Scene, point, true, true);
            EXPECT_FALSE(menu.m_IsOpen);
        }
        EXPECT_EQ(menu.m_SelectedIndex, 1);
    }

    TEST_F(UIDataTest, ManagedAutoPropertyAndNativeViewAreReadOnlyAcrossScriptStop)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        if (!Env::Get("OLO_UI_DATA_MONO"))
            GTEST_SKIP() << "Set OLO_UI_DATA_MONO=1 for the isolated Mono process";
        struct Restore
        {
            std::filesystem::path Original = std::filesystem::current_path();
            ~Restore()
            {
                std::filesystem::current_path(Original);
            }
        } restore;
        std::filesystem::current_path(OLO_TEST_EDITOR_ROOT);
        ScriptEngine::Init(false);
        struct Shutdown
        {
            ~Shutdown()
            {
                ScriptEngine::Shutdown();
            }
        } shutdown;
        ASSERT_TRUE(ScriptEngine::SetProjectAssembly("UIDataProject/Assets/Scripts/Binaries/UIData-Scripting.dll"));
        ScriptEngine::OnRuntimeStart(m_Scene.Raw());
        auto hud = Widget();
        auto& bar = hud.AddComponent<UIProgressBarComponent>();
        auto& binding = hud.GetComponent<UIDataComponent>();
        binding.m_Source.clear();
        hud.AddComponent<ScriptComponent>().ClassName = "UIData.Counter";
        ScriptEngine::OnCreateEntity(hud);
        EXPECT_EQ(binding.m_Property, "Sample");
        auto& ui = m_Scene->GetUIData();
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 42.0f);
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        ScriptEngine::OnUpdateEntity(hud, Timestep(1.0f));
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 43.0f);
        sol::state lua;
        lua.open_libraries(sol::lib::base);
        LuaScriptGlue::RegisterAllTypes(lua);
        lua["binding"] = &binding;
        lua.script("binding.property = 'Unsafe'");
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.0f);
        lua.script("binding.property = 'Sample'");
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 43.0f);
        Publish(1, 0.6f);
        {
            auto instance = ScriptEngine::GetEntityScriptInstance(hud.GetUUID());
            ASSERT_TRUE(instance);
            auto klass = instance->GetScriptClass();
            auto* read = klass->GetMethod("ReadTraffic", 0);
            ASSERT_NE(read, nullptr);
            bool threw = false;
            (void)klass->InvokeMethod(instance->GetManagedObject(), read, nullptr, &threw);
            ASSERT_FALSE(threw);
        }
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.6f);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetVersion(kTestGameView), 1u);
        lua.script("binding.source = ''");
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 43.0f);
        auto& label = hud.AddComponent<UITextComponent>();
        lua.script("binding.property = 'Caption'");
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_EQ(label.m_Text, "Network   /   1 s");
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        ScriptEngine::OnUpdateEntity(hud, Timestep(1.0f));
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_EQ(label.m_Text, "Network   /   2 s");
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        lua.script("binding.property = 'Sample'");
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_FLOAT_EQ(bar.m_Value, 44.0f);
        ScriptEngine::OnRuntimeStop();
        ui.Update(*m_Scene);
        EXPECT_FLOAT_EQ(bar.m_Value, 0.0f);
        EXPECT_TRUE(label.m_Text.empty());
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        ASSERT_TRUE(ScriptEngine::ReloadAssembly());
        ScriptEngine::OnRuntimeStart(m_Scene.Raw());
        ScriptEngine::OnCreateEntity(hud);
        EXPECT_EQ(binding.m_Property, "Caption");
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_EQ(label.m_Text, "Network   /   0 s");
        EXPECT_EQ(ui.Update(*m_Scene), 0u);
        ScriptEngine::OnRuntimeStop();
        EXPECT_EQ(ui.Update(*m_Scene), 1u);
        EXPECT_TRUE(label.m_Text.empty());
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);
#else
        GTEST_SKIP() << "C# scripting disabled";
#endif
    }
} // namespace OloEngine::Tests
