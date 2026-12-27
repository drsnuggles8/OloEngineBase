// OLO_TEST_LAYER: Functional

// Every key KESTREL reads can be found (#2207): on the Keys page of the pause menu, and in the tooltip
// of the control that does the same. The page is native (SettingsScreen::Keys), the tooltips are the
// HUD's (HudTooltips.cs): this compares the two lists.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/SettingsScreen.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/object.h>
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        // The single keys of a row: "Ctrl+G / Ctrl+L" names two, "[ / ]" too.
        std::set<std::string> KeysOf(std::string_view row)
        {
            std::set<std::string> keys;
            while (true)
            {
                const auto end = row.find(" / ");
                keys.emplace(row.substr(0, end));
                if (end == std::string_view::npos)
                    return keys;
                row.remove_prefix(end + 3);
            }
        }

        // What has no control on the screen to rest the pointer on: moving the camera, the keys that work in
        // every screen, and the operators' limit, which a lift's details spell out. The Keys page names them.
        const std::set<std::string, std::less<>> kPageOnly{ "Right mouse drag", "Mouse wheel", "Middle mouse drag", "W A S D / arrow keys, screen edge",
                                                            "Q / E, Page Up / Page Down", "Home", "F3", "F5", "F8", "F9", "F10" };
    } // namespace

    TEST(KestrelKeys, TheKeysPageNamesEachKeyOnce)
    {
        std::set<std::string> seen;
        for (const auto& row : SettingsScreen::Keys())
        {
            EXPECT_FALSE(std::string_view(row.Action).empty()) << row.Keys;
            for (const auto& key : KeysOf(row.Keys))
                EXPECT_TRUE(seen.insert(key).second) << key << " stands on the page twice";
        }
        for (const auto& row : kPageOnly)
            EXPECT_TRUE(std::ranges::any_of(SettingsScreen::Keys(), [&](const auto& other)
                                            { return row == other.Keys; }))
                << row << " is no longer on the page: update this list";
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelKeysScript : public KestrelScriptTest
    {
    };

    TEST_F(KestrelKeysScript, EveryKeyIsOnTheKeysPageAndInTheTooltipOfItsControl)
    {
        ScriptClass tooltips("Kestrel.UI", "HudTooltips");
        MonoMethod* describe = tooltips.GetMethod("DescribeKeys", 0);
        ASSERT_NE(describe, nullptr);
        bool threw = false;
        MonoObject* result = tooltips.InvokeMethod(nullptr, describe, nullptr, &threw);
        ASSERT_FALSE(threw);
        ASSERT_NE(result, nullptr);
        const std::unique_ptr<char, decltype(&mono_free)> text(mono_string_to_utf8(reinterpret_cast<MonoString*>(result)), mono_free);
        std::set<std::string> inTooltips;
        for (std::string_view rest(text.get()); !rest.empty();)
        {
            const auto end = rest.find('\n');
            inTooltips.emplace(rest.substr(0, end));
            rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        }
        ASSERT_GT(inTooltips.size(), 15u);

        std::set<std::string> onPage;
        for (const auto& row : SettingsScreen::Keys())
        {
            if (!kPageOnly.contains(std::string_view(row.Keys)))
                onPage.merge(KeysOf(row.Keys));
        }
        for (const auto& key : onPage)
            EXPECT_TRUE(inTooltips.contains(key)) << key << " is in no tooltip";
        for (const auto& key : inTooltips)
            EXPECT_TRUE(onPage.contains(key)) << key << " is not on the Keys page";
    }
#endif
} // namespace Kestrel::Tests
#endif
