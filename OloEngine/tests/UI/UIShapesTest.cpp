// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "TestTempDir.h"
#include <filesystem>
#include <fstream>
#include "OloEngine/Scene/SceneBinaryFormat.h"

#include "OloEngine/SaveGame/SaveGameComponentSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"
#include "OloEngine/UI/UIIconAtlas.h"
#include "OloEngine/UI/UIShapeStyle.h"
#include "OloEngine/UI/UIShapes.h"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>
#include <limits>
#include <vector>

namespace OloEngine::Tests
{
    TEST(UIShapesTest, BatchClipsRadiiAndExpandsOnlyTheShadowSides)
    {
        UIPanelComponent panel;
        panel.m_CornerRadii = { 1, 2, 3, 99 };
        panel.m_ShadowColor.a = 0.5f;
        panel.m_ShadowOffset = { 3, -4 };
        panel.m_ShadowBlur = 2;
        panel.m_BorderWidth = 1;
        const auto shape = UIShapes::Resolve(panel, 2);
        UIShapeBatch batch;
        batch.Append({ 10, 20 }, { 80, 16 }, shape, 37);
        ASSERT_EQ(batch.Count(), 1u);
        const auto* v = batch.Data();
        EXPECT_FLOAT_EQ(v[0].PositionLocal.x, 9.0f);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.y, 7.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.x, 101.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.y, 37.0f);
        EXPECT_FLOAT_EQ(v[0].Radii.z, 6);
        EXPECT_FLOAT_EQ(v[0].Radii.w, 8);
        EXPECT_FLOAT_EQ(v[0].SizeWidthDash.z, 2);
        EXPECT_EQ(v[3].EntityID, 37);
        for (u32 i = 1; i <= UIShapeBatch::Capacity; ++i)
            batch.Append({ 0, 0 }, { 10, 20 }, shape, 1);
        EXPECT_TRUE(batch.Full());
        EXPECT_EQ(batch.Count(), UIShapeBatch::Capacity);
        const auto* storage = batch.Data();
        batch.Clear();
        EXPECT_EQ(batch.Data(), storage);
        batch.Append({ 0, 0 }, { 10, 0 }, shape, 1);
        EXPECT_EQ(batch.Count(), 0u);
        panel.m_Pill = true;
        batch.Append({ 0, 0 }, { 80, 16 }, UIShapes::Resolve(panel, 1), 2);
        EXPECT_FLOAT_EQ(batch.Data()->Radii.x, 8);
        EXPECT_EQ(batch.Data()->EntityID, 2);
        batch.Reset();
        EXPECT_EQ(batch.Count(), 0u);
        EXPECT_EQ(batch.Data(), nullptr);
    }

    TEST(UIShapesTest, BatchMirrorsNegativeSizesWithoutDroppingShape)
    {
        UIPanelComponent panel;
        panel.m_CornerRadii = { 2, 4, 6, 8 };
        panel.m_ShadowColor.a = 0.5f;
        panel.m_ShadowOffset = { 3, -4 };
        panel.m_ShadowBlur = 2;
        panel.m_BorderWidth = 1;
        panel.m_Gradient = true;
        panel.m_GradientEnd = { 0.2f, 0.4f, 0.6f, 1.0f };
        const auto shape = UIShapes::Resolve(panel, 2);

        UIShapeBatch batch;
        // Mirrored X: position (90, 20), size (-80, 16) -> spans X [10, 90], Y [20, 36], centre (50, 28).
        // Shadow offset (6, -8) mirrors in X to (-6, -8) with blur 4 -> X expands by (-10, 0), Y by (-12, 0).
        batch.Append({ 90, 20 }, { -80, 16 }, shape, 41);
        ASSERT_EQ(batch.Count(), 1u);
        const auto* v = batch.Data();
        // Screen-space quad keeps positive winding (lo -> hi) and includes mirrored shadow.
        EXPECT_FLOAT_EQ(v[0].PositionLocal.x, -1.0f);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.y, 7.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.x, 91.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.y, 37.0f);
        // Local X is negated while local Y is preserved, so radii/shadow/icon mirror in X.
        EXPECT_FLOAT_EQ(v[0].PositionLocal.z, 51.0f);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.w, -21.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.z, -41.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.w, 9.0f);
        EXPECT_FLOAT_EQ(v[0].SizeWidthDash.x, 40.0f);
        EXPECT_FLOAT_EQ(v[0].SizeWidthDash.y, 8.0f);
        EXPECT_FLOAT_EQ(v[0].SizeWidthDash.z, 2.0f);
        EXPECT_EQ(v[0].EntityID, 41);

        // Mirrored Y: flips local Y so vertical gradient and top/bottom radii invert.
        batch.Clear();
        batch.Append({ 10, 36 }, { 80, -16 }, shape, 42);
        ASSERT_EQ(batch.Count(), 1u);
        v = batch.Data();
        EXPECT_LT(v[0].PositionLocal.x, v[2].PositionLocal.x);
        EXPECT_LT(v[0].PositionLocal.y, v[2].PositionLocal.y);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.x, 9.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.x, 101.0f);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.y, 19.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.y, 49.0f);
        EXPECT_FLOAT_EQ(v[0].PositionLocal.w, 9.0f);
        EXPECT_FLOAT_EQ(v[2].PositionLocal.w, -21.0f);

        // Zero and non-finite sizes remain rejected.
        batch.Clear();
        batch.Append({ 0, 0 }, { -10, 0 }, shape, 1);
        batch.Append({ 0, 0 }, { std::numeric_limits<f32>::quiet_NaN(), 10 }, shape, 1);
        batch.Append({ 0, 0 }, { -std::numeric_limits<f32>::infinity(), 10 }, shape, 1);
        EXPECT_EQ(batch.Count(), 0u);
    }

    TEST(UIShapesTest, SegmentsPreserveFractionAndTotalWidth)
    {
        UIProgressBarComponent bar;
        bar.m_MinValue = 10;
        bar.m_MaxValue = 30;
        bar.m_Value = 23;
        bar.m_Segments = 10;
        bar.m_SegmentGap = 2;
        const auto layout = UIShapes::LayoutBar(bar, 236, 2);
        EXPECT_FLOAT_EQ(layout.Length, 20);
        EXPECT_FLOAT_EQ(layout.Step * 9 + layout.Length, 236);
        EXPECT_FLOAT_EQ(layout.FillLength(5), 20);
        EXPECT_FLOAT_EQ(layout.FillLength(6), 10);
        EXPECT_FLOAT_EQ(layout.FillLength(7), 0);
        EXPECT_FLOAT_EQ(layout.Direction, 1);

        // A mirrored bar (negative length) keeps the positive layout and only
        // reports its direction, so gaps stay 4 units and the fills stay visible.
        const auto mirrored = UIShapes::LayoutBar(bar, -236, 2);
        EXPECT_FLOAT_EQ(mirrored.Direction, -1);
        EXPECT_FLOAT_EQ(mirrored.Length, 20);
        EXPECT_FLOAT_EQ(mirrored.Step, 24);
        EXPECT_FLOAT_EQ(mirrored.FillLength(5), 20);
        EXPECT_FLOAT_EQ(mirrored.FillLength(6), 10);
        EXPECT_FLOAT_EQ(mirrored.FillLength(7), 0);
        EXPECT_FLOAT_EQ(UIShapes::LayoutBar(bar, -18, 1).Direction, -1);

        bar.m_Value = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FLOAT_EQ(UIShapes::LayoutBar(bar, 18, 1).Fraction, 0);
        bar.m_MaxValue = 0;
        bar.m_Segments = 0;
        EXPECT_EQ(UIShapes::LayoutBar(bar, 18, 1).Segments, 1);
    }

    TEST(UIShapesTest, ThemeYamlRoundTripResolvesStatePrecedence)
    {
        const auto document = YAML::Load(R"(
Styles:
  Instrument:
    Background: [0.1, 0.2, 0.3, 1]
    CornerRadii: [10, 10, 6, 6]
    Border: [1, 1, 1, 0.25]
    BorderWidth: 1
    GradientEnd: [0.3, 0.4, 0.5, 1]
    ShadowOffset: [0, 4]
    ShadowBlur: 10
    ShadowColor: [0, 0, 0, 0.5]
    Hover: { Background: [0.4, 0, 0, 1] }
    Pressed: { Background: [0.5, 0, 0, 1] }
    Selected: { Background: [0.6, 0, 0, 1], Border: [0, 1, 1, 1] }
    Disabled: { Background: [0.2, 0, 0, 1], DashedBorder: true }
    Segments: 18
    SegmentGap: 1
)");
        const auto style = UIShapeStyle::Parse(YAML::Load(YAML::Dump(document))["Styles"]["Instrument"]);
        ASSERT_TRUE(style);
        UIPanelComponent panel;
        style->Apply(panel);
        EXPECT_FLOAT_EQ(UIShapes::Resolve(panel, 2).Offset.y, 8);
        EXPECT_FLOAT_EQ(UIShapes::Resolve(panel, 2).End.g, 0.4f);
        UIProgressBarComponent bar;
        style->Apply(bar);
        EXPECT_EQ(bar.m_Segments, 18);
        UIButtonComponent button;
        button.m_Selected = true;
        style->Apply(button);
        EXPECT_FLOAT_EQ(UIShapes::Resolve(button, 1).Fill.r, 0.6f);
        EXPECT_FLOAT_EQ(button.m_BorderColor.r, 0);
        button.m_State = UIButtonState::Hovered;
        EXPECT_FLOAT_EQ(UIShapes::Resolve(button, 1).Fill.r, 0.4f);
        button.m_State = UIButtonState::Pressed;
        EXPECT_FLOAT_EQ(UIShapes::Resolve(button, 1).Fill.r, 0.5f);
        button.m_Interactable = false;
        EXPECT_FLOAT_EQ(UIShapes::Resolve(button, 1).Fill.r, 0.2f);
        EXPECT_GT(UIShapes::Resolve(button, 1).Dash, 0);
        for (const auto* bad : { "ShadowBlur: .nan", "ShadowOffset: [0, .inf]", "Segments: 0",
                                 "CornerRadii: [2, 3]", "Disabled: {Border: [2, 1, 1, 1]}" })
            EXPECT_FALSE(UIShapeStyle::Parse(YAML::Load(bad))) << bad;
    }

    TEST(UIShapesTest, EveryInstrumentTileHasInkAndAGutter)
    {
        const auto pixels = UIIconAtlas::Rasterize();
        EXPECT_EQ(UIIconAtlas::Find("missing"), -1);
        int expected = 0;
        for (const auto* name : { "lift", "piste", "building", "slope", "runs", "depth", "quality", "stop",
                                  "test", "open", "demolish", "clock", "snow", "funds", "guests", "close" })
        {
            const int tile = UIIconAtlas::Find(name);
            ASSERT_EQ(tile, expected) << name;
            ++expected;
            u32 ink = 0;
            constexpr u32 side = UIIconAtlas::Tile;
            for (u32 y = 0; y < side; ++y)
                for (u32 x = 0; x < side; ++x)
                {
                    const u32 index = (tile / 4 * side + y) * UIIconAtlas::Width + tile % 4 * side + x;
                    if ((pixels[index] & 255u) >= 128)
                    {
                        ASSERT_TRUE(x > 0 && x + 1 < side && y > 0 && y + 1 < side) << name;
                        ++ink;
                    }
                }
            EXPECT_GT(ink, 0u) << name;
        }
    }

    namespace
    {
        template<typename T>
        void CheckPersistence(Entity entity, Entity copy, Entity loaded)
        {
            auto& authored = entity.GetComponent<T>();
            ASSERT_TRUE(copy.HasComponent<T>());
            ASSERT_TRUE(loaded.HasComponent<T>());
            EXPECT_TRUE(copy.GetComponent<T>() == authored);
            EXPECT_TRUE(loaded.GetComponent<T>() == authored);
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            SaveGameComponentSerializer::Serialize(writer, authored);
            T restored;
            FMemoryReader reader(bytes);
            SaveGameComponentSerializer::Serialize(reader, restored);
            EXPECT_FALSE(reader.IsError());
            EXPECT_TRUE(reader.AtEnd());
            EXPECT_TRUE(restored == authored);
        }
    } // namespace

    TEST(UIShapesTest, SceneCopyPackYamlAndSavePayloadRetainWidgetStyles)
    {
        auto scene = Scene::Create();
        auto entity = scene->CreateEntity("Instrument");
        auto& panel = entity.AddComponent<UIPanelComponent>();
        panel.m_CornerRadii = { 1, 2, 3, 4 };
        panel.m_ShadowBlur = 6;
        panel.m_ShadowOffset = { 0, -3 };
        panel.m_ShadowColor = { 0, 0, 0, 0.5f };
        panel.m_Gradient = true;
        panel.m_GradientEnd = { 1, 0, 0, 1 };
        auto& button = entity.AddComponent<UIButtonComponent>();
        button.m_Selected = true;
        button.m_Pill = true;
        button.m_BorderWidth = 2;
        button.m_DashedBorder = true;
        button.m_DisabledDashed = false;
        entity.AddComponent<UIImageComponent>().m_IconName = "snow";
        auto& bar = entity.AddComponent<UIProgressBarComponent>();
        bar.m_Segments = 18;
        bar.m_SegmentGap = 1;
        bar.m_CornerRadius = 4;
        const auto clone = Scene::Copy(scene);
        auto loaded = Scene::Create();
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(SceneSerializer(scene).SerializeToYAML()));
        const auto copy = clone->GetEntityByUUID(entity.GetUUID());
        const auto decoded = loaded->GetEntityByUUID(entity.GetUUID());
        ASSERT_TRUE(copy);
        ASSERT_TRUE(decoded);
        CheckPersistence<UIPanelComponent>(entity, copy, decoded);
        CheckPersistence<UIButtonComponent>(entity, copy, decoded);
        CheckPersistence<UIImageComponent>(entity, copy, decoded);
        CheckPersistence<UIProgressBarComponent>(entity, copy, decoded);

        const auto path = TempFile("styled.olo");
        const auto sidecar = std::filesystem::path(path).concat(".scenebin");
        ASSERT_TRUE(SceneSerializer(scene).Serialize(path));
        for (int pass = 0; pass < 3; ++pass)
        {
            SCOPED_TRACE(pass);
            // Load YAML, the current cache, then a stale cache that must fall back to YAML.
            if (pass == 2)
            {
                std::fstream file(sidecar, std::ios::binary | std::ios::in | std::ios::out);
                const u32 previous = OSceneFormat::CurrentVersion - 1;
                file.seekp(offsetof(OSceneFormat::FileHeader, Version));
                ASSERT_TRUE(file.write(reinterpret_cast<const char*>(&previous), sizeof(previous)));
            }
            auto fromDisk = Scene::Create();
            ASSERT_TRUE(SceneSerializer(fromDisk).Deserialize(path));
            OSceneFormat::FileHeader header;
            std::ifstream cache(sidecar, std::ios::binary);
            ASSERT_TRUE(cache.read(reinterpret_cast<char*>(&header), sizeof(header)));
            EXPECT_EQ(header.Version, OSceneFormat::CurrentVersion);
            auto disk = fromDisk->GetEntityByUUID(entity.GetUUID());
            ASSERT_TRUE(disk);
            EXPECT_TRUE(disk.GetComponent<UIPanelComponent>() == panel);
            EXPECT_TRUE(disk.GetComponent<UIButtonComponent>() == button);
            EXPECT_TRUE(disk.GetComponent<UIImageComponent>() == entity.GetComponent<UIImageComponent>());
            EXPECT_TRUE(disk.GetComponent<UIProgressBarComponent>() == bar);
        }
    }
} // namespace OloEngine::Tests
