// OLO_TEST_LAYER: Functional

// The front end's themes (#1759) are KESTREL's UI themes (#2071, #2095): the app shell's native
// menus mirror KestrelThemePresets token for token and the forms' parts number for number, and the player's one theme setting
// (UserSettings' Interface.Theme) drives both the menus and the C# HUD.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/MenuForm.h"
#include "Kestrel/Playtest/MenuTheme.h"

#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Core/UserSettings.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/object.h>
#endif

#include <gtest/gtest.h>

#include <array>
#include <charconv>
#include <filesystem>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelMenuTheme, ThemeKeysNameTheThemesAndAnythingElseIsTheDefault)
    {
        const auto themes = Menu::Themes();
        ASSERT_EQ(themes.size(), 4u);
        EXPECT_EQ(themes[0].Key, "glacier-instrument");
        EXPECT_EQ(themes[1].Key, "alpine-enamel");
        EXPECT_EQ(themes[2].Key, "timber-and-brass");
        EXPECT_EQ(themes[3].Key, "map-and-notebook");
        EXPECT_EQ(&Menu::ThemeFor("Alpine-Enamel"), &themes[1]) << "keys match case-insensitively, as KestrelThemePresets.TryParseKey";
        EXPECT_EQ(&Menu::ThemeFor(""), &themes[1]) << "no setting is the default theme, Alpine Enamel (#2283)";
        EXPECT_EQ(&Menu::ThemeFor("neon"), &themes[1]) << "an unknown key is the default theme";
        EXPECT_EQ(&Menu::ThemeFor("glacier-instrument"), &themes[0]) << "a look that was chosen stays";
        EXPECT_FALSE(Menu::IsThemeKey("neon"));
        EXPECT_TRUE(Menu::IsThemeKey("timber-and-brass"));
        // What KestrelThemePresets.TryParseKey also accepts, so the HUD and the menus read one
        // setting the same way: the KestrelThemeId name, around spaces.
        EXPECT_EQ(&Menu::ThemeFor("AlpineEnamel"), &themes[1]);
        EXPECT_EQ(&Menu::ThemeFor("  timber-and-brass "), &themes[2]);
        EXPECT_EQ(&Menu::ThemeFor("\xC2\xA0"
                                  "AlpineEnamel"
                                  "\xE3\x80\x80"),
                  &themes[1])
            << "Unicode spaces, as C#'s Trim()";
        EXPECT_FALSE(Menu::IsThemeKey("\xE2\x80"
                                      "XAlpineEnamel"))
            << "a broken UTF-8 sequence is no space";
    }

    // The player's settings as OloRuntime installs them, in a fresh temporary file; uninstalled after.
    class InstalledUserSettings
    {
      public:
        InstalledUserSettings()
        {
            // This process's own directory: two test runs never share the file.
            UserSettings::Install(FreshTempDir("kestrel-menu-theme") / "Settings.yaml", {});
        }
        ~InstalledUserSettings()
        {
            (void)UserSettings::ConsumePendingApply();
            UserSettings::Uninstall();
        }
        InstalledUserSettings(const InstalledUserSettings&) = delete;
        InstalledUserSettings& operator=(const InstalledUserSettings&) = delete;
    };

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelMenuThemeScript : public KestrelScriptTest
    {
      protected:
        [[nodiscard]] static std::string Invoke(ScriptClass& checks, MonoMethod* method, void** args)
        {
            bool threw = false;
            MonoObject* result = checks.InvokeMethod(nullptr, method, args, &threw);
            EXPECT_FALSE(threw);
            if (!result)
                return {};
            const std::unique_ptr<char, decltype(&mono_free)> text(mono_string_to_utf8(reinterpret_cast<MonoString*>(result)), mono_free);
            return text ? std::string(text.get()) : std::string{};
        }

        // "Name=value;" pairs as DescribeMenuTokens writes them.
        [[nodiscard]] static std::map<std::string, std::string> Parse(std::string_view text)
        {
            std::map<std::string, std::string> tokens;
            while (!text.empty())
            {
                const auto end = text.find(';');
                const auto pair = text.substr(0, end);
                const auto equals = pair.find('=');
                if (equals != std::string_view::npos)
                    tokens.emplace(std::string(pair.substr(0, equals)), std::string(pair.substr(equals + 1)));
                if (end == std::string_view::npos)
                    break;
                text.remove_prefix(end + 1);
            }
            return tokens;
        }

        [[nodiscard]] static std::vector<f32> Numbers(std::string_view text)
        {
            std::vector<f32> values;
            while (!text.empty())
            {
                const auto comma = text.find(',');
                const auto part = text.substr(0, comma);
                f32 value = 0.0f;
                const auto [_, error] = std::from_chars(part.data(), part.data() + part.size(), value);
                values.push_back(error == std::errc{} ? value : std::nanf(""));
                if (comma == std::string_view::npos)
                    break;
                text.remove_prefix(comma + 1);
            }
            return values;
        }
    };

    TEST_F(KestrelMenuThemeScript, EveryMenuTokenIsKestrelThemePresetsValue)
    {
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* describe = checks.GetMethod("DescribeMenuTokens", 1);
        ASSERT_NE(describe, nullptr);
        const auto themes = Menu::Themes();
        for (i32 id = 0; id < static_cast<i32>(themes.size()); ++id)
        {
            const auto& theme = themes[static_cast<sizet>(id)];
            void* arg = &id;
            const auto tokens = Parse(Invoke(checks, describe, &arg));
            ASSERT_FALSE(tokens.empty()) << "theme " << id;

            const auto text = [&](const char* name, std::string_view expected)
            {
                const auto it = tokens.find(name);
                ASSERT_NE(it, tokens.end()) << name;
                EXPECT_EQ(it->second, expected) << theme.Key << " " << name;
            };
            const auto numbers = [&](const char* name, std::initializer_list<f32> expected)
            {
                const auto it = tokens.find(name);
                ASSERT_NE(it, tokens.end()) << name;
                const auto values = Numbers(it->second);
                ASSERT_EQ(values.size(), expected.size()) << theme.Key << " " << name;
                sizet i = 0;
                for (const f32 value : expected)
                {
                    EXPECT_NEAR(values[i], value, 1e-6f) << theme.Key << " " << name << "[" << i << "]";
                    ++i;
                }
            };
            const auto colour = [&](const char* name, const glm::vec4& c)
            { numbers(name, { c.r, c.g, c.b, c.a }); };

            text("Key", theme.Key);
            text("IdName", theme.IdName);
            text("DisplayName", theme.DisplayName);
            text("Summary", theme.Summary);
            text("IsLight", theme.IsLight ? "1" : "0");
            text("Form", std::to_string(std::to_underlying(theme.Style)));
            colour("Surface", theme.Surface);
            colour("SurfaceRaised", theme.SurfaceRaised);
            colour("SurfaceInset", theme.SurfaceInset);
            colour("Hover", theme.Hover);
            colour("Pressed", theme.Pressed);
            colour("ActiveFill", theme.ActiveFill);
            colour("ActiveBorder", theme.ActiveBorder);
            colour("DisabledFill", theme.DisabledFill);
            colour("Border", theme.Border);
            colour("BorderSubtle", theme.BorderSubtle);
            colour("BorderStrong", theme.BorderStrong);
            colour("Text", theme.Text);
            colour("TextMuted", theme.TextMuted);
            colour("TextDisabled", theme.TextDisabled);
            colour("TextInverse", theme.TextInverse);
            colour("ActiveText", theme.ActiveText);
            colour("Accent", theme.Accent);
            colour("AccentHover", theme.AccentHover);
            colour("AccentSoft", theme.AccentSoft);
            colour("StateClosed", theme.StateClosed);
            colour("StateTest", theme.StateTest);
            colour("StateTestSoft", theme.StateTestSoft);
            colour("StateTestBorder", theme.StateTestBorder);
            colour("StateTestText", theme.StateTestText);
            colour("StateNeutralBorder", theme.StateNeutralBorder);
            text("DisplayFont", theme.DisplayFont);
            text("BodyFont", theme.BodyFont);
            text("NumericFont", theme.NumericFont);
            numbers("HeadingSize", { theme.HeadingSize });
            numbers("BodySize", { theme.BodySize });
            numbers("MicroLabelSize", { theme.MicroLabelSize });
            numbers("MicroLabelTracking", { theme.MicroLabelTracking });
            numbers("PanelRadius", { theme.PanelRadius });
            numbers("ControlRadius", { theme.ControlRadius });
            numbers("BorderWidth", { theme.BorderWidth });
            numbers("PanelPadding", { theme.PanelPadding });
            numbers("SectionGap", { theme.SectionGap });
            numbers("RowGap", { theme.RowGap });
            // 4 names, 2 flags, 25 colours, 3 fonts, 10 numbers: a token added on one side only fails here.
            EXPECT_EQ(tokens.size(), 44u) << theme.Key;
        }
    }

    // The menus' parts are the HUD's: every one the kit uses, in every paint, in every theme with a form.
    TEST_F(KestrelMenuThemeScript, EveryMenuPartIsCutAndPaintedAsTheHudsAre)
    {
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* describe = checks.GetMethod("DescribeMenuPart", 3);
        ASSERT_NE(describe, nullptr);
        struct Used
        {
            Menu::Part Part;
            const char* Name;
            std::vector<std::pair<Menu::Paint, const char*>> Paints;
        };
        using enum Menu::Paint;
        const std::vector<Used> used{
            { Menu::Part::Board, "Board", { { Board, "Board" } } },
            { Menu::Part::Title, "Title", { { Title, "Title" } } },
            { Menu::Part::Station, "Station", { { Plain, "Plain" } } },
            { Menu::Part::Button, "Button", { { Plain, "Plain" }, { Main, "Main" }, { Off, "Off" } } },
            { Menu::Part::Tab, "Tab", { { Plain, "Plain" }, { Main, "Main" }, { Off, "Off" } } },
            { Menu::Part::Disc, "Disc", { { Plain, "Plain" }, { Off, "Off" } } },
            { Menu::Part::Card, "Card", { { Plain, "Plain" }, { Off, "Off" } } },
        };
        const auto themes = Menu::Themes();
        u32 forms = 0;
        for (i32 id = 0; id < static_cast<i32>(themes.size()); ++id)
        {
            const auto& theme = themes[static_cast<sizet>(id)];
            if (!Menu::HasForm(theme))
                continue;
            ++forms;
            for (const auto& part : used)
            {
                for (const auto& [paint, paintName] : part.Paints)
                {
                    SCOPED_TRACE(std::format("{} {} {}", theme.Key, part.Name, paintName));
                    void* args[3] = { &id, ScriptEngine::CreateString(part.Name), ScriptEngine::CreateString(paintName) };
                    const auto values = Parse(Invoke(checks, describe, args));
                    const auto style = Menu::StyleOf(theme, part.Part, paint);
                    const auto& panel = style.Rest;
                    const auto numbers = [&](const char* name, std::initializer_list<f32> expected)
                    {
                        const auto it = values.find(name);
                        ASSERT_NE(it, values.end()) << name;
                        const auto read = Numbers(it->second);
                        ASSERT_EQ(read.size(), expected.size()) << name;
                        sizet i = 0;
                        for (const f32 value : expected)
                            EXPECT_NEAR(read[i++], value, 1e-6f) << name;
                    };
                    const auto colour = [&](const char* name, const glm::vec4& c)
                    { numbers(name, { c.r, c.g, c.b, c.a }); };
                    const bool line = panel.m_LineColor.a > 0.0f;
                    numbers("Outline", { static_cast<f32>(std::to_underlying(panel.m_Outline)) });
                    numbers("Size", { panel.m_OutlineSize });
                    colour("Corners", panel.m_CornerRadii);
                    numbers("Rim", { panel.m_BorderWidth });
                    // A line without paint is not drawn, so its width is not kept.
                    if (line)
                        numbers("Line", { panel.m_LineInset, panel.m_LineWidth });
                    numbers("Light", { panel.m_Sheen, panel.m_Depth, panel.m_Radial ? 1.0f : 0.0f });
                    numbers("Shadow", { panel.m_ShadowOffset.y, panel.m_ShadowBlur, panel.m_ShadowColor.a });
                    colour("Fill", panel.m_BackgroundColor);
                    colour("Hover", style.Hover);
                    colour("Pressed", style.Pressed);
                    colour("RimColour", panel.m_BorderColor);
                    colour("LineColour", panel.m_LineColor);
                    colour("Ink", style.Ink);
                    colour("End", panel.m_Gradient ? panel.m_GradientEnd : glm::vec4(0.0f));
                    static constexpr std::array<const char*, 4> kMaterials{ "None", "WoodDark", "WoodLight", "Paper" };
                    const auto material = values.find("Material");
                    ASSERT_NE(material, values.end());
                    EXPECT_EQ(material->second, kMaterials[std::to_underlying(style.Texture)]);
                    // The typeface on what is pressed, at rest and chosen.
                    if (part.Part == Menu::Part::Button || part.Part == Menu::Part::Tab || part.Part == Menu::Part::Disc)
                    {
                        for (const auto& [name, on] : { std::pair{ "Lettering", false }, std::pair{ "LetteringOn", true } })
                        {
                            const auto lettering = values.find(name);
                            ASSERT_NE(lettering, values.end());
                            EXPECT_EQ(lettering->second, Menu::LetteringOf(theme, part.Part, on)) << name;
                        }
                    }
                }
            }
        }
        EXPECT_EQ(forms, 3u);
    }

    // The menus name their textures by handle: the registry must have the same ones for the same files,
    // or a menu would be drawn without its wood and paper.
    TEST(KestrelMenuTheme, MaterialHandlesAreTheRegistrys)
    {
        AssetRegistry registry;
        ASSERT_TRUE(registry.Deserialize(ProjectDirectory() / "AssetRegistry.oar"));
        for (const auto material : { Menu::Material::WoodDark, Menu::Material::WoodLight, Menu::Material::Paper })
        {
            const auto metadata = registry.GetMetadata(AssetHandle{ Menu::HandleOf(material) });
            EXPECT_EQ(metadata.FilePath.generic_string(), Menu::PathOf(material));
            EXPECT_EQ(metadata.Type, AssetType::Texture2D);
        }
    }

    TEST_F(KestrelMenuThemeScript, AThemeChosenInSettingsRestylesTheHudOnItsNextUpdate)
    {
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* active = checks.GetMethod("ActiveThemeId", 0);
        MonoMethod* apply = checks.GetMethod("ApplyPreset", 1);
        ASSERT_NE(active, nullptr);
        ASSERT_NE(apply, nullptr);
        const auto activeTheme = [&]
        {
            bool threw = false;
            MonoObject* boxed = checks.InvokeMethod(nullptr, active, nullptr, &threw);
            EXPECT_FALSE(threw);
            return boxed ? *static_cast<i32*>(mono_object_unbox(boxed)) : -1;
        };
        const auto applyTheme = [&](i32 id)
        {
            void* arg = &id;
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, apply, &arg, &threw);
            EXPECT_FALSE(threw);
        };
        struct RestoreTheme
        {
            std::function<void()> Fn;
            ~RestoreTheme()
            {
                Fn();
            }
        } restore{ [&]
                   { applyTheme(1); } };

        // OloRuntime's player settings, fresh: no theme chosen yet.
        ASSERT_FALSE(UserSettings::IsInstalled());
        const InstalledUserSettings installed;
        Entity hud = m_Scene->CreateEntity("Kestrel HUD");
        hud.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        ScriptEngine::OnCreateEntity(hud);
        RunFrames(1);
        EXPECT_EQ(activeTheme(), 1) << "no setting starts the HUD on the default theme";

        // Settings' Apply changes the one setting.
        auto chosen = UserSettings::Get();
        chosen.Interface.Theme = "timber-and-brass";
        UserSettings::Set(chosen);
        RunFrames(1);
        EXPECT_EQ(activeTheme(), 2) << "the HUD follows the setting on its next update";

        // A theme set without the setting (the visual evidence stages) is not undone.
        applyTheme(0);
        RunFrames(2);
        EXPECT_EQ(activeTheme(), 0) << "the HUD reacts to a change of the setting, not to its value each frame";
    }

    TEST_F(KestrelMenuThemeScript, AScriptsThemeChoiceIsSavedAsThePlayersThemeAlone)
    {
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* save = checks.GetMethod("SaveThemeToSettings", 1);
        ASSERT_NE(save, nullptr);
        const auto saveTheme = [&](i32 id)
        {
            void* arg = &id;
            bool threw = false;
            MonoObject* boxed = checks.InvokeMethod(nullptr, save, &arg, &threw);
            EXPECT_FALSE(threw);
            return boxed && *static_cast<bool*>(mono_object_unbox(boxed));
        };

        ASSERT_FALSE(UserSettings::IsInstalled());
        EXPECT_TRUE(saveTheme(1)) << "a host without player settings (the editor) has nothing to save";

        const InstalledUserSettings installed;
        const u32 before = UserSettings::InterfaceRevision();
        ASSERT_TRUE(saveTheme(2));
        EXPECT_EQ(UserSettings::Get().Interface.Theme, "timber-and-brass") << "PlayerSettings.SaveUiTheme set the player's theme";
        EXPECT_NE(UserSettings::InterfaceRevision(), before) << "and moved the revision the HUD polls";
        EXPECT_FALSE(UserSettings::ConsumePendingApply()) << "a theme queues no display apply";
        EXPECT_EQ(UserSettings::LoadFromFile(UserSettings::GetPath()).Settings.Interface.Theme, "timber-and-brass") << "and saved it";
    }
#endif
} // namespace Kestrel::Tests
