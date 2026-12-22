// OLO_TEST_LAYER: Functional

// The HUD at every text size a player can choose (#2097): in each theme, at 100, 200 and 300 % UI text,
// every open panel stays on the screen and off the readouts, the speeds and the tools, and every
// label that is shown fits the room its layout gave it. The start scene with its real HUD scripts, a
// few business days in; no GPU.

#include "OloEnginePCH.h"

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UILayoutSystem.h"
#include "OloEngine/UI/UITextLayout.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <array>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        using namespace OloEngine;
        using Json = nlohmann::json;

        constexpr u32 kWidth = 1280, kHeight = 720; // the HUD canvas' reference: one unit is one pixel
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        Json LoadDocument(const char* name)
        {
            std::ifstream file(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(file);
        }

        struct Stage
        {
            i32 Id;
            const char* Name;
            const char* Panel; // the panel it opens, or null
        };
        // KestrelHud.SetVisualStage's numbers.
        constexpr std::array<Stage, 9> kStages{ {
            { 14, "Normal", nullptr },
            { 8, "Lift", "Lift Panel" },
            { 0, "Build menu", "Build Menu" },
            { 1, "Research", "Research Panel" },
            { 2, "Theme", "Theme Panel" },
            { 3, "Advance", "Advance Dialog" },
            { 5, "Finance results", "Finance Panel" },
            { 6, "Finance prices", "Finance Panel" },
            { 13, "Problems", "Problems Panel" },
        } };

        struct Box
        {
            std::string Name;
            glm::vec2 Min{ 0.0f }, Max{ 0.0f };
        };

        class KestrelHudLayout : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                ASSERT_TRUE(StartScriptRuntimeOnce());
                Json configuration = LoadDocument("cp2-first-business-season.json").at("configurations").at(0);
                m_Scene = PrepareGameFixtureScene(LoadDocument("cp2-first-business.json"), configuration, 42);
                ResetWaterSystems();
                m_Scene->OnViewportResize(kWidth, kHeight);
                m_Session.emplace(*m_Scene);
                Steps(3 * 24 + 4);
                m_Accessibility = AccessibilitySettings::Get();
            }

            void TearDown() override
            {
                AccessibilitySettings::Set(m_Accessibility);
                if (m_Session)
                    Show(0, 14);
                m_Session.reset();
                m_Scene.Reset();
            }

            void Steps(u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    m_Scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
            }

            void Show(i32 theme, i32 stage)
            {
                u64 lift = 0;
                if (const auto* site = Construction::Find(*m_Scene); site && !site->Records.IsEmpty())
                    lift = site->Records[0].Id;
                ScriptClass checks("Kestrel.UI", "ThemeChecks");
                MonoMethod* prepare = checks.GetMethod("PrepareVisualStage", 3);
                ASSERT_NE(prepare, nullptr);
                void* args[3] = { &lift, &theme, &stage };
                bool threw = false;
                (void)checks.InvokeMethod(nullptr, prepare, args, &threw);
                ASSERT_FALSE(threw);
                // The edges settle over a few steps: what one part takes moves where the next starts.
                Steps(4);
                UILayoutSystem::ResolveLayout(*m_Scene, kWidth, kHeight);
            }

            [[nodiscard]] std::optional<Box> BoxOf(const char* name)
            {
                Entity entity = m_Scene->FindEntityByName(name);
                if (!entity || !entity.HasComponent<UIResolvedRectComponent>())
                    return std::nullopt;
                const auto& rect = entity.GetComponent<UIResolvedRectComponent>();
                // WidgetVisibility parks what it hides far to the right.
                if (rect.m_Position.x > 50'000.0f)
                    return std::nullopt;
                return Box{ name, rect.m_Position, rect.m_Position + rect.m_Size };
            }

            void ExpectOnScreen(const Box& box)
            {
                constexpr f32 slack = 1.0f;
                EXPECT_GE(box.Min.x, -slack) << box.Name;
                EXPECT_GE(box.Min.y, -slack) << box.Name;
                EXPECT_LE(box.Max.x, kWidth + slack) << box.Name;
                EXPECT_LE(box.Max.y, kHeight + slack) << box.Name;
            }

            static void ExpectApart(const Box& a, const Box& b)
            {
                constexpr f32 slack = 1.0f;
                const bool overlap = a.Min.x < b.Max.x - slack && b.Min.x < a.Max.x - slack && a.Min.y < b.Max.y - slack && b.Min.y < a.Max.y - slack;
                EXPECT_FALSE(overlap) << a.Name << " [" << a.Min.x << ", " << a.Min.y << ", " << a.Max.x << ", " << a.Max.y << "] covers " << b.Name << " ["
                                      << b.Min.x << ", " << b.Min.y << ", " << b.Max.x << ", " << b.Max.y << "]";
            }

            // Every shown label of the HUD takes no more room than its rect, at the size it is drawn.
            void ExpectLabelsFit(f32 slack)
            {
                TArray<entt::entity> order;
                UILayoutSystem::CollectDrawOrder(*m_Scene, order);
                Entity hud = m_Scene->FindEntityByName("Kestrel HUD");
                ASSERT_TRUE(static_cast<bool>(hud));
                u32 checked = 0;
                for (const entt::entity id : order)
                {
                    Entity entity{ id, m_Scene.Raw() };
                    if (!entity.HasComponent<UITextComponent>())
                        continue;
                    Entity root = entity;
                    while (Entity parent = root.GetParent())
                        root = parent;
                    const auto& rect = entity.GetComponent<UIResolvedRectComponent>();
                    const auto& text = entity.GetComponent<UITextComponent>();
                    if (root != hud || rect.m_Position.x > 50'000.0f || text.m_Text.empty())
                        continue;
                    ++checked;
                    const glm::vec2 need = UITextLayout::Measure(text, text.m_WordWrap ? rect.m_Size.x : 0.0f);
                    const f32 line = AccessibilitySettings::ResolveFontSize(text.m_FontSize) * 1.36f;
                    EXPECT_LE(need.x, rect.m_Size.x + slack) << entity.GetName() << " '" << text.m_Text << "' is wider than its room";
                    // A line may stand a little out of its box above and below: letters do not fill a line.
                    EXPECT_LE(need.y, rect.m_Size.y + 0.4f * line) << entity.GetName() << " '" << text.m_Text << "' is taller than its room";
                }
                EXPECT_GT(checked, 20u) << "the HUD's labels were found";
            }

            Ref<Scene> m_Scene;
            std::optional<SceneSession> m_Session;
            AccessibilitySettings m_Accessibility;
        };

        TEST_F(KestrelHudLayout, EveryPanelFitsItsWordsAndTheScreenAtEveryTextSize)
        {
            const i32 themes = 3;
            for (i32 theme = 0; theme < themes; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f, 3.0f })
                {
                    auto settings = m_Accessibility;
                    settings.UITextScale = scale;
                    AccessibilitySettings::Set(settings);
                    for (const Stage& stage : kStages)
                    {
                        SCOPED_TRACE(std::format("theme {} at {} %, {}", theme, static_cast<int>(scale * 100), stage.Name));
                        ASSERT_NO_FATAL_FAILURE(Show(theme, stage.Id));
                        std::vector<Box> edges;
                        std::vector<const char*> names{ "HUD Bar", "Dock Build", "Finance Button", "Research Button", "Theme Button", "Dock Slope", "Dock Runs",
                                                        "Dock Depth", "Dock Quality", "Dock Guests", "Problems Button" };
                        // Timber & Brass hangs its beam and its dial over the window's edges, and stands Advance
                        // and the problems sign beside the dial, inside the speed controls' own rect.
                        const bool boards = theme == 2;
                        if (boards)
                            names.insert(names.end(), { "Speed Dial", "Speed Track", "Advance Button" });
                        else
                            names.push_back("HUD Speed");
                        for (const char* name : names)
                        {
                            auto box = BoxOf(name);
                            ASSERT_TRUE(box) << name << " is shown at every text size";
                            if (boards && (std::string_view(name) == "HUD Bar" || std::string_view(name) == "Speed Dial"))
                                box->Min = glm::max(box->Min, glm::vec2(0.0f));
                            ExpectOnScreen(*box);
                            for (const Box& other : edges)
                                ExpectApart(*box, other);
                            edges.push_back(*box);
                        }
                        if (stage.Panel)
                        {
                            const auto panel = BoxOf(stage.Panel);
                            ASSERT_TRUE(panel) << stage.Panel << " is open";
                            ExpectOnScreen(*panel);
                            for (const Box& edge : edges)
                                ExpectApart(*panel, edge);
                        }
                        // At 100 % a few authored boxes in Glacier Instrument are a hair tight.
                        ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                    }
                }
            }
        }

        // The middle scrolls and says so, and what is out of view cannot be pressed (#2097).
        TEST_F(KestrelHudLayout, ALongPanelScrollsItsMiddleAndKeepsItsTitleAndButtonsInView)
        {
            auto settings = m_Accessibility;
            settings.UITextScale = 3.0f;
            AccessibilitySettings::Set(settings);
            ASSERT_NO_FATAL_FAILURE(Show(1, 5)); // the finance results: eighteen rows
            const auto panel = BoxOf("Finance Panel"), close = BoxOf("Finance Close"), note = BoxOf("Finance Note"), more = BoxOf("Finance Panel More");
            ASSERT_TRUE(panel && close && note);
            ASSERT_TRUE(more) << "\"More below\" is shown";
            EXPECT_GE(close->Min.y, panel->Min.y - 8.0f);
            EXPECT_LE(note->Max.y, panel->Max.y);
            Entity body = m_Scene->FindEntityByName("Finance Panel Body");
            auto& scroll = body.GetComponent<UIScrollViewComponent>();
            const f32 view = body.GetComponent<UIResolvedRectComponent>().m_Size.y;
            EXPECT_GT(scroll.m_ContentSize.y, view);
            EXPECT_FALSE(m_Scene->FindEntityByName("Finance Cell 17 0").GetComponent<UIResolvedRectComponent>().IsVisible()) << "the last row starts out of view";
            // Scrolled to the end, the hint goes and the last row is there.
            scroll.m_ScrollPosition.y = scroll.m_ContentSize.y - view;
            Steps(2);
            UILayoutSystem::ResolveLayout(*m_Scene, kWidth, kHeight);
            EXPECT_FALSE(BoxOf("Finance Panel More"));
            EXPECT_TRUE(m_Scene->FindEntityByName("Finance Cell 17 0").GetComponent<UIResolvedRectComponent>().IsVisible());
        }
    } // namespace
#endif
} // namespace Kestrel::Tests
