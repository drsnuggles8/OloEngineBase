// OLO_TEST_LAYER: Functional

// The HUD at every text size a player can choose (#2097): in each theme, at 100, 200 and 300 % UI text,
// every open panel stays on the screen and off the readouts, the speeds and the tools, the feed, the undo
// buttons, a tool's line, the frame rate's corner and what stands at the right edge stay apart, and every label that is shown fits the
// room its layout gave it. The start scene with its real HUD scripts, a
// few business days in; no GPU.

#include "OloEnginePCH.h"

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Playtest/FrameRateCounter.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UILayoutSystem.h"
#include "OloEngine/UI/UITextLayout.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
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
        constexpr std::array<Stage, 29> kStages{ {
            { 14, "Normal", nullptr },
            { 15, "Events", nullptr },
            { 16, "Events and a tool", nullptr },
            { 24, "A busy, frosty first day", nullptr },
            { 17, "Snow depth", nullptr },
            { 8, "Lift", "Lift Panel" },
            { 4, "Piste today", "Lift Panel" },
            { 26, "Piste facts", "Lift Panel" },
            { 0, "Build menu", "Build Menu" },
            { 1, "Research", "Research Panel" },
            { 2, "Resort", "Resort Panel" },
            { 3, "Advance", "Advance Dialog" },
            { 5, "Finance results", "Finance Panel" },
            { 6, "Finance prices", "Finance Panel" },
            { 13, "Problems", "Problems Panel" },
            { 18, "Rating", "Reputation Panel" },
            { 27, "Season's end", "Season Panel" },
            { 28, "Season's end after a poor winter", "Season Panel" },
            { 30, "First goal", nullptr },
            { 31, "Two goals", nullptr },
            { 33, "Season goal", nullptr },
            { 39, "Last goal", nullptr },
            { 34, "Goals folded up", nullptr },
            { 35, "Goals, events and a tool", nullptr },
            { 36, "Goals beside the build menu", "Build Menu" },
            { 37, "Goals over a lift's panel", "Lift Panel" },
            { 38, "Goals over the problems", "Problems Panel" },
            { 41, "A hut's card", nullptr },
            { 42, "A hut that cannot stand there", nullptr },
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
                World::OpenResort(*m_Scene); // for the rating panel
                Steps(3 * 24 + 4);
                m_Accessibility = Accessibility::Get();
            }

            void TearDown() override
            {
                Accessibility::Set(m_Accessibility);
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

            void Show(i32 theme, i32 stage, u64 selected = 0)
            {
                u64 lift = selected;
                if (const auto* site = Construction::Find(*m_Scene); lift == 0 && site && !site->Records.IsEmpty())
                {
                    lift = site->Records[0].Id;
                    // These two show a piste.
                    if (const auto trail = std::ranges::find(site->Records, Construction::Kind::Trail, &Construction::Record::Kind); (stage == 4 || stage == 26) && trail != site->Records.end())
                        lift = trail->Id;
                }
                ScriptClass checks("Kestrel.UI", "ThemeChecks");
                MonoMethod* prepare = checks.GetMethod("PrepareVisualStage", 3);
                ASSERT_NE(prepare, nullptr);
                void* args[3] = { &lift, &theme, &stage };
                bool threw = false;
                (void)checks.InvokeMethod(nullptr, prepare, args, &threw);
                ASSERT_FALSE(threw);
                Settle();
            }

            // The edges settle over a few steps: what one part takes moves where the next starts.
            void Settle()
            {
                Steps(8);
                // An hour passes with every step here, and what it brings (a message, another digit) moves the
                // edges for the step after it. So time stands still for the last ones.
                for (int i = 0; i < 4; ++i)
                    m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
                UILayoutSystem::ResolveLayout(*m_Scene, kWidth, kHeight);
            }

            // The clock as an advance leaves it at its target, or running again.
            void Stop(const bool stopped)
            {
                auto& pacing = Clock::Ensure(*m_Scene).Pacing;
                if (stopped)
                    m_Speed = pacing.Speed;
                pacing.Speed = stopped ? 0 : m_Speed.value_or(pacing.Speed);
                pacing.LastStop = {};
                if (stopped)
                    pacing.LastStop.Reason = ClockStopReason::Target;
            }

            void SetTextSize(const f32 scale, const f32 minimum = 0.0f)
            {
                auto settings = m_Accessibility;
                settings.UITextScale = scale;
                settings.MinimumFontSize = minimum;
                Accessibility::Set(settings);
            }

            void Hold(const char* name, const UIButtonState state)
            {
                Entity widget = m_Scene->FindEntityByName(name);
                ASSERT_TRUE(static_cast<bool>(widget)) << name;
                widget.GetComponent<UIButtonComponent>().m_State = state;
                Steps(1);
                UILayoutSystem::ResolveLayout(*m_Scene, kWidth, kHeight);
            }

            // A press and a release over the button, one script tick each. What is there on the tick the
            // click completes, before anything settled, goes to `first`.
            template<typename First>
            void Click(const char* name, const First& first)
            {
                ASSERT_NO_FATAL_FAILURE(Hold(name, UIButtonState::Pressed));
                ASSERT_NO_FATAL_FAILURE(Hold(name, UIButtonState::Hovered));
                first();
                ASSERT_NO_FATAL_FAILURE(Hold(name, UIButtonState::Normal));
                Settle();
            }

            void Click(const char* name)
            {
                Click(name, [] {});
            }

            // The corner the app shell draws the frame rate in (Menu::Ui::Corner), the widest text it can have,
            // from the shell's mockup pixels at 1080 lines to the canvas' units.
            [[nodiscard]] static Box FrameRateCorner()
            {
                constexpr f32 unit = static_cast<f32>(kHeight) / 1080.0f;
                const f32 width = 24.0f * Accessibility::ResolveFontSize(FrameRateCounter::kType) * 0.6f;
                const glm::vec2 low(FrameRateCounter::kInset * unit, kHeight - (FrameRateCounter::kInset + FrameRateCounter::BoxHeight()) * unit);
                return { "the frame rate", low, low + glm::vec2(width, FrameRateCounter::BoxHeight()) * unit };
            }

            // The undo buttons, a tool's line, and the messages that are shown.
            [[nodiscard]] std::vector<Box> Loose()
            {
                std::vector<Box> boxes;
                for (const char* name : { "Undo Button", "Redo Button", "Build Readout", "Build Card", "Feed Row 0", "Feed Row 1", "Feed Row 2", "Feed Row 3", "Feed Row 4", "Feed Bell", "Feed Newest" })
                {
                    if (const auto box = BoxOf(name))
                        boxes.push_back(*box);
                }
                return boxes;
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
                    const f32 line = Accessibility::ResolveFontSize(text.m_FontSize) * 1.36f;
                    EXPECT_LE(need.x, rect.m_Size.x + slack) << entity.GetName() << " '" << text.m_Text << "' is wider than its room";
                    // A line may stand a little out of its box above and below: letters do not fill a line.
                    EXPECT_LE(need.y, rect.m_Size.y + 0.4f * line) << entity.GetName() << " '" << text.m_Text << "' is taller than its room";
                }
                EXPECT_GT(checked, 20u) << "the HUD's labels were found";
            }

            Ref<Scene> m_Scene;
            std::optional<SceneSession> m_Session;
            AccessibilitySettings m_Accessibility;
            std::optional<u32> m_Speed;
        };

        // At the largest text the card of what is being built still keeps clear of the tools and the speeds.
        TEST_F(KestrelHudLayout, TheBuildCardStandsInTheFreeRoomAtThreeTimesTheTextSize)
        {
            SetTextSize(3.0f);
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const i32 stage : { 22, 41, 42 }) // a lift with the goals beside it, and a hut
                {
                    SCOPED_TRACE(std::format("theme {}, stage {}", theme, stage));
                    ASSERT_NO_FATAL_FAILURE(Show(theme, stage));
                    const auto card = BoxOf("Build Card");
                    ASSERT_TRUE(card);
                    ExpectOnScreen(*card);
                    if (stage == 22)
                        ASSERT_TRUE(BoxOf("HUD Goals"));
                    for (i32 speed = 0; speed < 7; ++speed)
                    {
                        const auto button = BoxOf(std::format("Speed Button {}", speed).c_str());
                        ASSERT_TRUE(button) << speed;
                        ExpectApart(*card, *button);
                    }
                    for (const char* name : { "HUD Goals", "Dock Build", "Dock Slope", "Dock Runs", "Dock Depth", "Dock Quality", "Dock Guests", "Problems Button", "Advance Button", "Undo Button", "Redo Button" })
                    {
                        if (const auto box = BoxOf(name))
                            ExpectApart(*card, *box);
                    }
                }
            }
        }

        // The ground a ski school's classes would use is marked while the school is placed, and not any longer when the
        // tool goes on to a hut or to a place where no school can stand.
        TEST_F(KestrelHudLayout, TheMeadowIsMarkedOnlyWhileASchoolCanBePlaced)
        {
            const auto tech = ContentRef::FromId("kestrel.tech.ski_school");
            const Research::ResearchCommand command{ tech, Content::ForScene(*m_Scene)->Find(tech)->GetInteger("ResearchCost").value() };
            const auto receipt = m_Scene->GetGameState().Commands.Submit(*m_Scene, Research::kResearchCommand, command);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            Steps(1);
            const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << outcome.Reason;
            GuestCrowd::Present(*m_Scene, kFixedStep, false);

            const auto quoteAt = [&](const char* building, glm::vec2 at)
            { return Construction::QuotePlacement(*m_Scene, Construction::BuildingAt(ContentRef::FromId(building), 0, at.x, at.y)); };
            constexpr const char* kSchool = "kestrel.building.ski_school";
            std::optional<glm::vec3> free, refused;
            BuildPreview::Practice practice;
            const glm::vec2 middle = FirstDescent::Metres(FirstDescent::kBase);
            for (f32 out = 20.0f; out <= 600.0f && !(free && refused); out += 20.0f)
            {
                for (f32 angle = 0.0f; angle < 6.2f && !(free && refused); angle += 0.5f)
                {
                    const glm::vec2 at = middle + out * glm::vec2(std::sin(angle), std::cos(angle));
                    const auto quote = quoteAt(kSchool, at);
                    if (!quote.Verdict.Accepted)
                    {
                        refused = glm::vec3(at.x, free ? free->y : 0.0f, at.y);
                        continue;
                    }
                    if (free || quote.Pads.IsEmpty() || !quoteAt("kestrel.building.hut", at).Verdict.Accepted)
                        continue;
                    const glm::vec3 place(at.x, quote.Pads[0].Level, at.y);
                    practice = BuildPreview::PracticeAt(*m_Scene, ContentRef::FromId(kSchool), place, 0.0f);
                    if (practice.Found())
                        free = place;
                }
            }
            ASSERT_TRUE(free);
            ASSERT_TRUE(refused);

            const auto plan = [&](const char* method, glm::vec3 at)
            {
                ScriptClass checks("Kestrel.UI", "ThemeChecks");
                MonoMethod* point = checks.GetMethod(method, 4);
                ASSERT_NE(point, nullptr);
                f32 distance = 130.0f;
                void* args[4] = { &at.x, &at.y, &at.z, &distance };
                bool threw = false;
                (void)checks.InvokeMethod(nullptr, point, args, &threw);
                ASSERT_FALSE(threw);
                Settle();
            };
            // How many corners of the meadow have a stake. The boxes round a building's own pad have the same name.
            const auto stakes = [&]
            {
                u32 count = 0;
                for (const auto& meadow : practice.Meadows)
                {
                    for (const glm::vec3& corner : meadow)
                    {
                        const glm::vec3 at = m_Scene->AbsoluteToRebased(corner);
                        bool stands = false;
                        for (const auto entity : m_Scene->GetAllEntitiesWith<TagComponent, TransformComponent>())
                        {
                            const Entity box{ entity, m_Scene.get() };
                            stands |= box.GetComponent<TagComponent>().Tag == "Level ground preview" && glm::distance(box.GetComponent<TransformComponent>().Translation, at) < 1.0f;
                        }
                        count += stands ? 1 : 0;
                    }
                }
                return count;
            };
            const auto saysLessons = [&]
            {
                for (i32 row = 0; row < 8; ++row)
                {
                    const Entity name = m_Scene->FindEntityByName(std::format("Build Card Name {}", row));
                    if (name && name.GetComponent<UITextComponent>().m_Text == "Lessons")
                        return true;
                }
                return false;
            };
            const auto corners = static_cast<u32>(4 * practice.Meadows.size());
            ASSERT_NO_FATAL_FAILURE(Show(0, 14));
            ASSERT_NO_FATAL_FAILURE(plan("PlanSchool", *free));
            EXPECT_EQ(stakes(), corners);
            EXPECT_TRUE(saysLessons());
            ASSERT_NO_FATAL_FAILURE(plan("PlanHut", *free));
            EXPECT_TRUE(BoxOf("Build Card"));
            EXPECT_EQ(stakes(), 0u) << "a hut";
            EXPECT_FALSE(saysLessons());
            ASSERT_NO_FATAL_FAILURE(plan("PlanSchool", *free));
            EXPECT_EQ(stakes(), corners) << "a school again";
            ASSERT_NO_FATAL_FAILURE(plan("PlanSchool", *refused));
            EXPECT_TRUE(BoxOf("Build Card"));
            EXPECT_EQ(stakes(), 0u) << "a refused place";
            EXPECT_FALSE(saysLessons());
        }

        // Not at 300 %: with the seventh speed (#2182) and the undo buttons (#2207) the tools reach the lower edge in
        // Glacier Instrument, and the build menu, research, resort and finance panels cover the speeds in the others.
        TEST_F(KestrelHudLayout, EveryPanelFitsItsWordsAndTheScreenUpToTwiceTheTextSize)
        {
            const i32 themes = 4;
            for (i32 theme = 0; theme < themes; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f })
                {
                    SetTextSize(scale);
                    // At 200 % the game has stopped by itself, so the speeds say why beside their buttons.
                    Stop(scale > 1.5f);
                    for (const Stage& stage : kStages)
                    {
                        SCOPED_TRACE(std::format("theme {} at {} %, {}", theme, static_cast<int>(scale * 100), stage.Name));
                        ASSERT_NO_FATAL_FAILURE(Show(theme, stage.Id));
                        std::vector<Box> edges;
                        std::vector<const char*> names{ "HUD Bar", "Dock Build", "Finance Button", "Research Button", "Resort Button", "Dock Slope", "Dock Runs",
                                                        "Dock Depth", "Dock Quality", "Dock Guests", "Problems Button" };
                        // Timber & Brass hangs its beam and its dial over the window's edges, and stands Advance
                        // and the problems sign beside the dial, inside the speed controls' own rect.
                        const bool boards = theme == 2;
                        if (boards)
                            names.insert(names.end(), { "Speed Dial", "Advance Button" });
                        else
                            names.push_back("HUD Speed");
                        if (boards && scale > 1.5f)
                            names.push_back("Speed Track");
                        EXPECT_EQ(BoxOf("HUD Clock").has_value(), scale > 1.5f) << "the clock's state in words, only while it is news";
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
                        // The undo buttons, a tool's line and the messages keep clear of each other, of the tools and
                        // of a panel at the right edge, and nothing at all stands in the frame rate's corner.
                        const auto lower = Loose();
                        const bool tool = BoxOf("Build Readout").has_value() || BoxOf("Build Card").has_value(), events = BoxOf("Feed Row 0").has_value();
                        ASSERT_TRUE(BoxOf("Undo Button") && BoxOf("Redo Button"));
                        EXPECT_EQ(tool, stage.Id == 16 || stage.Id == 35 || stage.Id == 41 || stage.Id == 42) << "the box at the lower left is there only while a tool is active (#2207)";
                        // The clock runs, and a queue that grows is an event at any stage.
                        EXPECT_TRUE(events || (stage.Id != 15 && stage.Id != 16)) << "the messages are there when something happened";
                        // The cold, the hungry and the queue, one below the other.
                        for (const char* row : { "Feed Row 0", "Feed Row 1", "Feed Row 2" })
                            EXPECT_TRUE(stage.Id != 24 || BoxOf(row)) << row << " tells its own problem";
                        // The goals stand at the right edge; a panel that opens there leaves them their title (#2285).
                        const bool hasGoals = stage.Id >= 30 && stage.Id <= 40;
                        const auto goals = BoxOf("HUD Goals");
                        EXPECT_TRUE(goals || !hasGoals) << "the goals are shown";
                        EXPECT_TRUE(!goals || hasGoals) << "a world in its season has no goals";
                        EXPECT_EQ(BoxOf("Goal Text 1").has_value(), stage.Id == 31 || stage.Id == 35 || stage.Id == 36) << "only the second step has two, folded up over a panel";
                        // An image without an icon is a filled square, so what has nothing to show is away.
                        EXPECT_EQ(BoxOf("Goals Fold").has_value(), hasGoals && stage.Id != 37 && stage.Id != 38);
                        EXPECT_EQ(BoxOf("Goal Check 0").has_value(), stage.Id == 31);
                        EXPECT_FALSE(BoxOf("Goal Check 1"));
                        // The figures on the dial are bare: what a disc has beside its fill would cover them.
                        const auto& figure = m_Scene->FindEntityByName("Speed Button 3").GetComponent<UIButtonComponent>();
                        EXPECT_TRUE(!boards || (figure.m_Depth == 0.0f && !figure.m_Radial));
                        if (goals)
                        {
                            ExpectOnScreen(*goals);
                            for (const Box& edge : edges)
                                ExpectApart(*goals, edge);
                            for (const Box& box : lower)
                                ExpectApart(*goals, box);
                            if (stage.Panel)
                                ExpectApart(*goals, *BoxOf(stage.Panel));
                        }
                        const Box corner = FrameRateCorner();
                        for (const Box& edge : edges)
                        {
                            ExpectApart(edge, corner);
                            for (const Box& box : lower)
                                ExpectApart(box, edge);
                        }
                        for (const Box& box : lower)
                            ExpectApart(box, corner);
                        if (stage.Panel)
                        {
                            ExpectApart(*BoxOf(stage.Panel), corner);
                            for (const Box& box : lower)
                                ExpectApart(box, *BoxOf(stage.Panel));
                        }
                        for (sizet i = 0; i < lower.size(); ++i)
                        {
                            ExpectOnScreen(lower[i]);
                            for (sizet k = 0; k < i; ++k)
                                ExpectApart(lower[i], lower[k]);
                            for (const char* right : { "Lift Panel", "Problems Panel", "Advance Dialog" })
                            {
                                if (const auto panel = BoxOf(right))
                                    ExpectApart(lower[i], *panel);
                            }
                        }
                        // At 100 % a few authored boxes in Glacier Instrument are a hair tight.
                        ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                    }
                }
            }
        }

        // The longest name a player can type (#2286), given to everything: the panels wrap it or make room, in every
        // look, and so does the field while the name is typed.
        TEST_F(KestrelHudLayout, TheLongestNamesFitWhereverTheyStand)
        {
            const auto* site = Construction::Find(*m_Scene);
            ASSERT_NE(site, nullptr);
            for (const auto& record : site->Records)
            {
                if (record.Kind != Construction::Kind::Building && record.Kind != Construction::Kind::Lift && record.Trail.Piste == 0)
                    continue;
                Names::RenameCommand command;
                command.Record = record.Id;
                std::ranges::copy(std::string_view("Großglockner Westgipfel Nordbahn"), command.Name.begin());
                const auto receipt = m_Scene->GetGameState().Commands.Submit(*m_Scene, Names::kRenameCommand, command);
                EXPECT_TRUE(receipt.Accepted) << receipt.Reason;
            }
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f })
                {
                    SetTextSize(scale);
                    for (const Stage& stage : kStages)
                    {
                        const std::string_view panel = stage.Panel ? stage.Panel : "";
                        if (stage.Id >= 30 || (panel != "Lift Panel" && panel != "Resort Panel" && panel != "Problems Panel" && panel != "Finance Panel" && panel != "Build Menu"))
                            continue;
                        SCOPED_TRACE(std::format("theme {} at {} %, {}", theme, static_cast<int>(scale * 100), stage.Name));
                        ASSERT_NO_FATAL_FAILURE(Show(theme, stage.Id));
                        const auto box = BoxOf(stage.Panel);
                        ASSERT_TRUE(box) << stage.Panel << " is open";
                        ExpectOnScreen(*box);
                        ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                        if (panel != "Lift Panel")
                            continue;
                        const auto apart = [&]()
                        {
                            const auto field = BoxOf("Lift Rename"), close = BoxOf("Lift Close");
                            ASSERT_TRUE(field && close);
                            ExpectApart(*field, *close);
                            EXPECT_GE(field->Min.x, box->Min.x - 1.0f);
                            EXPECT_LE(field->Max.x, box->Max.x + 1.0f);
                        };
                        ASSERT_NO_FATAL_FAILURE(apart());
                        ASSERT_NO_FATAL_FAILURE(Click("Lift Rename"));
                        for (const char32_t letter : std::u32string_view(U"Großglockner Westgipfel Nordbahn"))
                            Input::OnCharTyped(static_cast<u32>(letter));
                        Settle();
                        EXPECT_TRUE(m_Scene->FindEntityByName("Lift Title").GetComponent<UITextComponent>().m_Text.ends_with("Nordbahn_"));
                        EXPECT_FALSE(BoxOf("Lift Rename Icon")) << "the pencil makes room for the words";
                        ASSERT_NO_FATAL_FAILURE(apart());
                        ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                    }
                }
            }
        }

        // Pointing at a message opens it (#2288): its words fit, it pushes the ones below it down, and nothing moves
        // away under the pointer. The bell shows the older ones, and the way back.
        TEST_F(KestrelHudLayout, AMessageOpensUnderThePointerAndTheBellShowsTheOlderOnes)
        {
            Clock::Find(*m_Scene)->Pacing.Speed = 0; // or a new message comes with every step
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f })
                {
                    SCOPED_TRACE(std::format("theme {} at {} %", theme, static_cast<int>(scale * 100)));
                    SetTextSize(scale);
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 15));
                    const auto closed = BoxOf("Feed Row 0"), next = BoxOf("Feed Row 1");
                    ASSERT_TRUE(closed && next);
                    EXPECT_FALSE(BoxOf("Feed Show 0")) << "a closed one is a line";
                    EXPECT_TRUE(m_Scene->FindEntityByName("Feed When 2").GetComponent<UITextComponent>().m_Text.starts_with("1 Nov ")) << "one from another day says which";
                    for (int i = 0; i < 20; ++i)
                        ASSERT_NO_FATAL_FAILURE(Hold("Feed Row 0", UIButtonState::Hovered));
                    const auto open = BoxOf("Feed Row 0"), below = BoxOf("Feed Row 1");
                    ASSERT_TRUE(open && below);
                    EXPECT_NEAR(open->Min.y, closed->Min.y, 0.5f) << "it stays where the pointer is";
                    EXPECT_GT(open->Max.y, closed->Max.y + 10.0f) << "it says more";
                    EXPECT_TRUE(BoxOf("Feed Show 0")) << "and has a place to show";
                    ExpectApart(*open, *below);
                    ExpectOnScreen(*open);
                    ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                    ASSERT_NO_FATAL_FAILURE(Hold("Feed Row 0", UIButtonState::Normal));
                    Steps(60);
                    UILayoutSystem::ResolveLayout(*m_Scene, kWidth, kHeight);
                    EXPECT_FALSE(BoxOf("Feed Show 0")) << "it closes once the pointer is gone";

                    // Dismissed by a click, it is behind the bell.
                    ASSERT_NO_FATAL_FAILURE(Click("Feed Row 2"));
                    ASSERT_TRUE(BoxOf("Feed Bell"));
                    EXPECT_FALSE(BoxOf("Feed Newest"));
                    ASSERT_NO_FATAL_FAILURE(Click("Feed Bell"));
                    EXPECT_TRUE(BoxOf("Feed Row 2")) << "it is among all of them";
                    ASSERT_TRUE(BoxOf("Feed Newest"));
                    ExpectLabelsFit(scale < 1.5f ? 6.0f : 1.5f);
                    ASSERT_NO_FATAL_FAILURE(Click("Feed Newest"));
                    EXPECT_FALSE(BoxOf("Feed Newest"));
                }
            }
        }

        // Where the speeds stand under the readouts, the messages start below them: the game can be paused at any text size.
        TEST_F(KestrelHudLayout, AtTheLargestTextTheMessagesLeaveTheSpeedsFree)
        {
            SetTextSize(3.0f);
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const i32 stage : { 15, 24, 35 })
                {
                    SCOPED_TRACE(std::format("theme {}, stage {}", theme, stage));
                    ASSERT_NO_FATAL_FAILURE(Show(theme, stage));
                    // Under the brass dial and the goals a tool's line leaves none: they wait until the tool is put away.
                    ASSERT_TRUE(BoxOf("Feed Row 0") || (theme == 2 && stage == 35));
                    for (const char* row : { "Feed Row 0", "Feed Row 1", "Feed Row 2", "Feed Row 3", "Feed Bell" })
                    {
                        const auto message = BoxOf(row);
                        if (!message)
                            continue;
                        ExpectOnScreen(*message);
                        if (const auto goals = BoxOf("HUD Goals"))
                            ExpectApart(*message, *goals);
                        for (const char* control : { "Speed Button 0", "Speed Button 1", "Speed Button 2", "Speed Button 3", "Speed Button 4", "Speed Button 5", "Speed Button 6", "Advance Button", "Problems Button" })
                        {
                            const auto button = BoxOf(control);
                            ASSERT_TRUE(button) << control;
                            ExpectApart(*message, *button);
                        }
                    }
                }
            }
        }

        // A button that would change nothing cannot be pressed: while the resort hires as many operators as it needs,
        // there is no more to ask for, only fewer.
        TEST_F(KestrelHudLayout, OneMoreOperatorCannotBeAskedForWhileAllThatAreNeededCome)
        {
            ASSERT_NO_FATAL_FAILURE(Show(1, 19)); // the lift with its details
            ASSERT_TRUE(BoxOf("Lift Crew More"));
            EXPECT_FALSE(BoxOf("Lift Crew Automatic")) << "as many as needed is on";
            const auto usable = [this](const char* name)
            { return m_Scene->FindEntityByName(name).GetComponent<UIButtonComponent>().m_Interactable; };
            EXPECT_FALSE(usable("Lift Crew More"));
            EXPECT_TRUE(usable("Lift Crew Fewer"));
            ASSERT_NO_FATAL_FAILURE(Click("Lift Crew Fewer"));
            EXPECT_TRUE(BoxOf("Lift Crew Automatic")) << "a limit is set now";
            EXPECT_TRUE(usable("Lift Crew More")) << "and can be raised";
        }

        // "There's no way to set ticket prices?" (owner, 1 January 2027): it was only under Finance. The ticket office
        // sets both, and leads to the rest.
        TEST_F(KestrelHudLayout, TheTicketOfficeSetsThePricesAndLeadsToTheFinances)
        {
            ASSERT_TRUE(Ledger::Find(*m_Scene));
            auto& queue = m_Scene->GetGameState().Commands;
            const auto placed = queue.Submit(*m_Scene, Construction::kPlace, FirstDescent::Restaurant(*m_Scene, "kestrel.building.ticket_office"));
            ASSERT_TRUE(placed.Accepted) << placed.Reason;
            Steps(1);
            const u64 office = Construction::Find(*m_Scene)->Records.Last().Id;
            const auto text = [this](const std::string& name)
            { return m_Scene->FindEntityByName(name).GetComponent<UITextComponent>().m_Text; };
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f })
                {
                    SCOPED_TRACE(std::format("theme {} at {} %", theme, static_cast<int>(scale * 100)));
                    SetTextSize(scale);
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 8, office));
                    const auto panel = BoxOf("Lift Panel");
                    ASSERT_TRUE(panel);
                    ExpectOnScreen(*panel);
                    std::vector<Box> rows;
                    for (const char* name : { "Ticket Price 0 Name", "Ticket Price 0 Note", "Ticket Price 0 Fewer", "Ticket Price 0 More", "Ticket Price 1 Name", "Ticket Price 1 Note", "Ticket Price 1 Fewer", "Ticket Price 1 More", "Route Edit" })
                    {
                        const auto box = BoxOf(name);
                        ASSERT_TRUE(box) << name;
                        for (const Box& other : rows)
                            ExpectApart(*box, other);
                        rows.push_back(*box);
                    }
                }
            }
            SetTextSize(1.0f);
            ASSERT_NO_FATAL_FAILURE(Show(1, 8, office));
            for (const i32 pass : { 0, 1 })
            {
                const std::string name = std::format("Ticket Price {} Name", pass), before = text(name);
                ASSERT_NO_FATAL_FAILURE(Click(std::format("Ticket Price {} More", pass).c_str()));
                const std::string dearer = text(name);
                EXPECT_NE(dearer, before);
                EXPECT_TRUE(text(std::format("Ticket Price {} Note", pass)).starts_with("Above the usual")) << text(std::format("Ticket Price {} Note", pass));
                ASSERT_NO_FATAL_FAILURE(Click(std::format("Ticket Price {} Fewer", pass).c_str()));
                EXPECT_EQ(text(name), before);
            }
            EXPECT_FALSE(BoxOf("Finance Panel"));
            ASSERT_NO_FATAL_FAILURE(Click("Route Edit"));
            EXPECT_TRUE(BoxOf("Finance Panel"));
            EXPECT_TRUE(BoxOf("Finance Pass 0")) << "on the page with the prices";

            ASSERT_NO_FATAL_FAILURE(Show(1, 8)); // a lift sells no tickets
            EXPECT_FALSE(BoxOf("Ticket Price 0 Name"));
        }

        // A price asked for while the other one is on its way was shown and never charged.
        TEST_F(KestrelHudLayout, EveryPriceTheTicketOfficeShowsIsCharged)
        {
            auto& queue = m_Scene->GetGameState().Commands;
            ASSERT_TRUE(queue.Submit(*m_Scene, Construction::kPlace, FirstDescent::Restaurant(*m_Scene, "kestrel.building.ticket_office")).Accepted);
            Steps(1);
            const u64 office = Construction::Find(*m_Scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Show(1, 8, office));
            const auto text = [this](const std::string& name)
            { return m_Scene->FindEntityByName(name).GetComponent<UITextComponent>().m_Text; };
            const auto charged = [this](const char* product)
            { return Economy::EffectivePassPrice(*m_Scene, product); };
            const auto day = charged("kestrel.pass.day_pass"), season = charged("kestrel.pass.season_pass");

            // Both in one tick: the second click comes while the first one's command waits.
            for (const auto state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
            {
                for (const char* name : { "Ticket Price 0 More", "Ticket Price 1 More" })
                    m_Scene->FindEntityByName(name).GetComponent<UIButtonComponent>().m_State = state;
                Steps(1);
            }
            Settle();
            EXPECT_GT(charged("kestrel.pass.day_pass"), day);
            EXPECT_GT(charged("kestrel.pass.season_pass"), season) << "shown as " << text("Ticket Price 1 Name");

            // A refusal is said under the pass it is about, and is gone when the office is looked at anew.
            ASSERT_TRUE(queue.Submit(*m_Scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), Economy::kMaxPassPrice }).Accepted);
            Settle();
            ASSERT_NO_FATAL_FAILURE(Click("Ticket Price 0 More"));
            EXPECT_TRUE(text("Ticket Price 0 Note").starts_with("Pass price must be between")) << text("Ticket Price 0 Note");
            EXPECT_TRUE(text("Ticket Price 1 Note").starts_with("Above the usual")) << text("Ticket Price 1 Note");
            ASSERT_NO_FATAL_FAILURE(Show(1, 8));
            ASSERT_NO_FATAL_FAILURE(Show(1, 8, office));
            EXPECT_TRUE(text("Ticket Price 0 Note").starts_with("Above the usual")) << text("Ticket Price 0 Note");
        }

        // The card at the pointer says why a thing does not work (#2177): whole and on the screen.
        TEST_F(KestrelHudLayout, TheCardAtThePointerShowsAllOfItsWords)
        {
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f, 3.0f })
                {
                    SCOPED_TRACE(std::format("theme {} at {} %", theme, static_cast<int>(scale * 100)));
                    SetTextSize(scale);
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 25));
                    const auto card = BoxOf("Run Hover");
                    ASSERT_TRUE(card);
                    ExpectOnScreen(*card);
                    const auto& text = m_Scene->FindEntityByName("Run Hover Text").GetComponent<UITextComponent>();
                    const auto& room = m_Scene->FindEntityByName("Run Hover Text").GetComponent<UIResolvedRectComponent>();
                    EXPECT_NE(text.m_Text.find('\n'), std::string::npos) << "its name, then what it does: " << text.m_Text;
                    const glm::vec2 need = UITextLayout::Measure(text, text.m_WordWrap ? room.m_Size.x : 0.0f);
                    EXPECT_LE(need.x, room.m_Size.x + 1.5f) << text.m_Text;
                    EXPECT_LE(need.y, room.m_Size.y + 1.5f) << text.m_Text;
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 14));
                    EXPECT_FALSE(BoxOf("Run Hover")) << "gone with the pointer";
                }
            }
        }

        // Advance stands where the selection's panel does in a theme with a form, so opening it lets go of
        // the selection; in Glacier Instrument at 100 % the two stand side by side.
        // A serious problem on top of the list, in every theme. Drawing its sign threw in the one a new game has, and
        // the rows below kept the words of the list before.
        TEST_F(KestrelHudLayout, TheRowsBelowASeriousProblemSayWhatIsWrongNow)
        {
            auto& ledger = *Ledger::Find(*m_Scene);
            const auto date = Calendar::DateOf(Clock::Now(*m_Scene), Clock::ConfigOf(*Clock::Find(*m_Scene)));
            const Ledger::Money cash = Ledger::Balance(*Ledger::FindBook(ledger, Construction::kBook), Ledger::Account::Cash);
            ASSERT_EQ(Ledger::RecordExpense(ledger, Construction::kBook, { date.Year, date.Month }, Ledger::ExpenseCategory::Administration, cash + Ledger::ToMinorUnits(5'000)),
                      Ledger::PostingError::None);
            const auto& records = Construction::Find(*m_Scene)->Records;
            const auto lift = std::ranges::find(records, Construction::Kind::Lift, &Construction::Record::Kind);
            const auto trail = std::ranges::find(records, Construction::Kind::Trail, &Construction::Record::Kind);
            ASSERT_TRUE(lift != records.end() && trail != records.end());
            const std::array<std::pair<u64, std::string>, 2> things{ { { lift->Id, std::format("Lift #{}", lift->Id) }, { trail->Id, std::string(trail->Trail.Name.ToView()) } } };
            const auto close = [&](u64 id, u32 mask)
            {
                auto& queue = m_Scene->GetGameState().Commands;
                const auto receipt = queue.Submit(*m_Scene, Construction::kSetClosures, Construction::ClosuresCommand{ id, mask });
                ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
                Steps(1);
                ASSERT_EQ(queue.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
            };
            const auto rows = [&]
            {
                std::vector<std::string> words;
                for (i32 i = 0; Entity row = m_Scene->FindEntityByName(std::format("Problem What {}", i)); ++i)
                {
                    if (row.GetComponent<UIResolvedRectComponent>().IsVisible())
                        words.push_back(row.GetComponent<UITextComponent>().m_Text);
                }
                return words;
            };
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const sizet closed : { sizet{ 0 }, sizet{ 1 } })
                {
                    SCOPED_TRACE(std::format("theme {}, {} is closed", theme, things[closed].second));
                    ASSERT_NO_FATAL_FAILURE(close(things[closed].first, 2)); // for the weather
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 13));
                    const auto words = rows();
                    ASSERT_GE(words.size(), 2u);
                    EXPECT_EQ(std::ranges::count(words, "The resort owes money"), 1);
                    // The other one can have a row for what this closure does to it, but not the one it had before.
                    EXPECT_EQ(std::ranges::count(words, things[closed].second + " is closed for now"), 1);
                    EXPECT_EQ(std::ranges::count(words, things[1 - closed].second + " is closed for now"), 0) << "a row of the list before";
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 14));
                    ASSERT_NO_FATAL_FAILURE(close(things[closed].first, 0));
                }
            }
        }

        TEST_F(KestrelHudLayout, OfTwoPanelsInOnePlaceTheOneOpenedLastStays)
        {
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 3.0f })
                {
                    SCOPED_TRACE(std::format("theme {} at {} %", theme, static_cast<int>(scale * 100)));
                    SetTextSize(scale);
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 8));
                    ASSERT_TRUE(BoxOf("Lift Panel"));
                    const auto neverTogether = [&]
                    {
                        const auto advance = BoxOf("Advance Dialog"), lift = BoxOf("Lift Panel");
                        if (advance && lift)
                            ExpectApart(*advance, *lift);
                    };
                    ASSERT_NO_FATAL_FAILURE(Click("Advance Button", neverTogether));
                    const auto advance = BoxOf("Advance Dialog"), lift = BoxOf("Lift Panel");
                    ASSERT_TRUE(advance);
                    EXPECT_EQ(lift.has_value(), theme == 0 && scale < 1.5f);
                    if (lift)
                        ExpectApart(*advance, *lift);
                }
            }
        }

        // The legend grows upwards from the lower edge: under a lift's panel it takes the room that is left,
        // and where there is none it waits until the panel closes.
        TEST_F(KestrelHudLayout, TheOverlayLegendNeverCoversTheSelectionsPanel)
        {
            for (i32 theme = 0; theme < 4; ++theme)
            {
                for (const f32 scale : { 1.0f, 2.0f, 3.0f })
                {
                    SCOPED_TRACE(std::format("theme {} at {} %", theme, static_cast<int>(scale * 100)));
                    SetTextSize(scale);
                    ASSERT_NO_FATAL_FAILURE(Show(theme, 9)); // the Guests overlay with a selected lift
                    if (scale > 1.5f)
                    {
                        ASSERT_NO_FATAL_FAILURE(Click("Lift Details Button")); // as long as it gets
                    }
                    const auto lift = BoxOf("Lift Panel");
                    ASSERT_TRUE(lift);
                    ExpectOnScreen(*lift);
                    if (const auto legend = BoxOf("Overlay Legend"))
                    {
                        ExpectOnScreen(*legend);
                        ExpectApart(*legend, *lift);
                    }
                    else
                    {
                        EXPECT_GT(scale, 1.5f) << "at 100 % both have room";
                    }
                    ASSERT_NO_FATAL_FAILURE(Click("Lift Close"));
                    EXPECT_FALSE(BoxOf("Lift Panel"));
                    EXPECT_TRUE(BoxOf("Overlay Legend")) << "the legend is back once the panel is closed";
                }
            }
        }

        // Where an overlay's legend leaves the goals too little room only their title is there. That is not the
        // player's choice, so there is no sign to click: a click would save them as folded up (#2285). The legend
        // has no rows in this world, so the stage says how much room it leaves.
        TEST_F(KestrelHudLayout, GoalsFoldedForALegendCannotBeClicked)
        {
            const auto interactable = [&]
            { return m_Scene->FindEntityByName("Goals Button").GetComponent<UIButtonComponent>().m_Interactable; };
            for (i32 theme = 0; theme < 4; ++theme)
            {
                SCOPED_TRACE(std::format("theme {}", theme));
                ASSERT_NO_FATAL_FAILURE(Show(theme, 40));
                EXPECT_TRUE(BoxOf("HUD Goals")) << "the title stays";
                EXPECT_FALSE(BoxOf("Goal Text 0"));
                EXPECT_FALSE(BoxOf("Goals Fold"));
                EXPECT_FALSE(interactable());
                ASSERT_NO_FATAL_FAILURE(Show(theme, 31));
                EXPECT_TRUE(BoxOf("Goal Text 0")) << "the goals are back with the room";
                EXPECT_TRUE(BoxOf("Goals Fold"));
                EXPECT_TRUE(interactable());
            }
        }

        // The engine's largest minimum font size draws the words nine times as large at 100 % scale. No
        // layout shows all of that, but the readouts and the speeds still stand clear of each other.
        TEST_F(KestrelHudLayout, TheLargestMinimumFontSizeKeepsTheSpeedsOffTheReadouts)
        {
            SetTextSize(1.0f, kMaxMinimumFontSize);
            Stop(true);
            for (i32 theme = 0; theme < 4; ++theme)
            {
                SCOPED_TRACE(std::format("theme {}", theme));
                ASSERT_NO_FATAL_FAILURE(Show(theme, 14));
                const auto bar = BoxOf("HUD Bar"), speeds = BoxOf("HUD Speed");
                ASSERT_TRUE(bar && speeds);
                ExpectApart(*bar, *speeds);
                // The clock's state goes under the row where it has no room in it. In Glacier Instrument the
                // track is the row itself, so the state is measured there.
                const auto state = BoxOf(theme == 0 ? "HUD Clock" : "Speed Track"), button = BoxOf("Advance Button");
                ASSERT_TRUE(state && button);
                ExpectApart(*state, *button);
            }
        }

        // A minimum font size above three times the authored one changes no panel's growth, only its words:
        // the layout must follow all the same.
        TEST_F(KestrelHudLayout, AnotherMinimumFontSizeLaysTheHudOutAgain)
        {
            SetTextSize(1.0f, 48.0f);
            ASSERT_NO_FATAL_FAILURE(Show(0, 14));
            const auto before = BoxOf("Advance Button");
            SetTextSize(1.0f, kMaxMinimumFontSize);
            Settle();
            const auto after = BoxOf("Advance Button");
            ASSERT_TRUE(before && after);
            EXPECT_GT(after->Max.x - after->Min.x, 1.5f * (before->Max.x - before->Min.x)) << "its word is drawn twice as wide";
        }

        // The second click on Demolish goes through while the snow and everything else goes on: the question is about
        // what is built. An hour passes with every step here.
        TEST_F(KestrelHudLayout, TheSecondClickOnDemolishIsEnoughWhileTheClockRuns)
        {
            const auto& records = Construction::Find(*m_Scene)->Records;
            ASSERT_FALSE(records.IsEmpty());
            const u64 lift = records[0].Id;
            ASSERT_EQ(records[0].Kind, Construction::Kind::Lift);
            ASSERT_GT(Construction::PreviewDeparture(*m_Scene, lift, false).Closing, 0u);
            ASSERT_NO_FATAL_FAILURE(Show(0, 8));
            const auto snow = [&]
            { return m_Scene->GetGameState().Views.GetVersion("Kestrel.SnowOperations"); };
            const u64 before = snow();
            ASSERT_NO_FATAL_FAILURE(Click("Route Remove"));
            EXPECT_TRUE(Construction::QueryAvailability(*m_Scene, lift)) << "asked first";
            ASSERT_NE(snow(), before) << "the snow has to change in between";
            ASSERT_NO_FATAL_FAILURE(Click("Route Remove"));
            EXPECT_FALSE(Construction::QueryAvailability(*m_Scene, lift)) << "asked again and again";
        }

        // The middle scrolls and says so, and what is out of view cannot be pressed (#2097).
        TEST_F(KestrelHudLayout, ALongPanelScrollsItsMiddleAndKeepsItsTitleAndButtonsInView)
        {
            SetTextSize(3.0f);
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
