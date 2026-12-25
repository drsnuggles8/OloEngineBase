// OLO_TEST_LAYER: L8
// A widget shows a picture the right way up and in the file's own colours (#2245): plain, nine-slice, as a
// panel's background (stretched and tiled) and over a place in the world; the texture loose and from a pack.
#include "OloEnginePCH.h"
#include "ProjectIsolation.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "TestPaths.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        struct ImagePath
        {
            RenderingPath Path;
            const char* Name;
        };
        constexpr ImagePath ImagePaths[] = {
            { RenderingPath::Forward, "Forward" },
            { RenderingPath::ForwardPlus, "ForwardPlus" },
            { RenderingPath::Deferred, "Deferred" }
        };

        // The picture: a block of its own colour in each corner and an amber one in the middle.
        constexpr int Side = 64;
        constexpr int Block = 16;
        using Texel = std::array<u8, 3>;
        struct Patch
        {
            const char* Name;
            glm::ivec2 At; // its upper left corner, from the picture's upper left
            Texel Colour;
        };
        constexpr Patch Patches[] = {
            { "top left", { 0, 0 }, { 200, 40, 40 } },
            { "top right", { 48, 0 }, { 40, 160, 60 } },
            { "bottom left", { 0, 48 }, { 50, 80, 200 } },
            { "bottom right", { 48, 48 }, { 90, 90, 90 } },
            { "amber middle", { 24, 24 }, { 255, 176, 32 } },
        };
        constexpr f32 HalfBlock = Block / 2.0f;

        bool WritePicture(const std::filesystem::path& path)
        {
            std::vector<u8> texels;
            for (int y = 0; y < Side; ++y)
            {
                for (int x = 0; x < Side; ++x)
                {
                    const auto patch = std::ranges::find_if(Patches, [&](const Patch& p)
                                                            { return x >= p.At.x && x < p.At.x + Block && y >= p.At.y && y < p.At.y + Block; });
                    const Texel colour = patch != std::end(Patches) ? patch->Colour : Texel{ 24, 32, 48 };
                    texels.insert(texels.end(), { colour[0], colour[1], colour[2], 255 });
                }
            }
            return stbi_write_png(path.string().c_str(), Side, Side, 4, texels.data(), Side * 4) != 0;
        }

        // A frame is read back bottom row first.
        std::vector<u8> TopDown(const std::vector<u8>& pixels, sizet stride)
        {
            std::vector<u8> top;
            top.reserve(pixels.size());
            for (sizet row = pixels.size() / stride; row-- > 0;)
                top.insert(top.end(), pixels.begin() + static_cast<std::ptrdiff_t>(row * stride), pixels.begin() + static_cast<std::ptrdiff_t>((row + 1) * stride));
            return top;
        }

        bool WriteEvidence(const std::string& name, const std::vector<u8>& top, u32 width, u32 height)
        {
            const auto destination = std::filesystem::path("assets/tests/visual") / (name + ".png");
            std::filesystem::create_directories(destination.parent_path());
            return stbi_write_png(destination.string().c_str(), static_cast<int>(width), static_cast<int>(height), 4, top.data(), static_cast<int>(width * 4)) != 0;
        }
    } // namespace

    class UIImageEvidenceTest : public RendererAttachedTest, public ::testing::WithParamInterface<ImagePath>
    {
      protected:
        static constexpr u32 Width = 800, Height = 600;
        Entity m_Canvas;
        Entity m_Plain, m_Linear, m_Tinted, m_NineSlice, m_InWorld, m_Panel, m_Tiled, m_Flat;

        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        Entity Widget(const char* name, f32 x, f32 y, f32 width, f32 height)
        {
            Entity entity = GetScene().CreateEntity(name);
            entity.SetParent(m_Canvas);
            auto& rect = entity.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = rect.m_AnchorMax = rect.m_Pivot = glm::vec2(0);
            rect.m_AnchoredPosition = { x, y };
            rect.m_SizeDelta = { width, height };
            return entity;
        }

        Entity Image(const char* name, f32 x, f32 y, f32 width, f32 height)
        {
            Entity entity = Widget(name, x, y, width, height);
            entity.AddComponent<UIImageComponent>();
            return entity;
        }

        void BuildScene() override
        {
            GetScene().SetRenderingPath(GetParam().Path);
            auto camera = GetScene().CreateEntity("Camera");
            auto& lens = camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(45.0f), 0.1f, 100.0f);
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 5.0f };
            EnableRendering(Width, Height);
            m_Canvas = GetScene().CreateEntity("Canvas");
            m_Canvas.AddComponent<UICanvasComponent>();
            auto& canvas = m_Canvas.AddComponent<UIRectTransformComponent>();
            canvas.m_AnchorMin = glm::vec2(0);
            canvas.m_AnchorMax = glm::vec2(1);
            canvas.m_SizeDelta = glm::vec2(0);

            m_Plain = Image("Plain", 10, 10, 128, 128);
            m_NineSlice = Image("Nine slices", 150, 10, 160, 120);
            m_NineSlice.GetComponent<UIImageComponent>().m_BorderInsets = glm::vec4(Block);
            m_Tinted = Image("Tinted", 480, 10, 128, 128);
            m_Tinted.GetComponent<UIImageComponent>().m_Color = { 0.5f, 0.5f, 0.5f, 1.0f };
            m_Linear = Image("Linear", 150, 400, 128, 128);
            m_Panel = Widget("Panel", 330, 10, 128, 128);
            m_Panel.AddComponent<UIPanelComponent>().m_BackgroundColor = glm::vec4(1);
            m_Tiled = Widget("Tiled panel", 10, 400, 128, 128);
            auto& tiled = m_Tiled.AddComponent<UIPanelComponent>();
            tiled.m_BackgroundColor = glm::vec4(1);
            tiled.m_TextureTile = Side;
            m_Flat = Image("No texture", 320, 400, 64, 64);
            m_Flat.GetComponent<UIImageComponent>().m_Color = { 0.4f, 0.6f, 0.8f, 1.0f };

            const auto place = GetScene().CreateEntity("Place");
            m_InWorld = Image("Over a place", 0, 0, 96, 96);
            auto& anchor = m_InWorld.AddComponent<UIWorldAnchorComponent>();
            anchor.m_TargetEntity = place.GetUUID();
            anchor.m_WorldOffset = glm::vec3(0);
        }

        void Show(const Ref<Texture2D>& colour, const Ref<Texture2D>& data)
        {
            for (Entity image : { m_Plain, m_NineSlice, m_Tinted, m_InWorld })
                image.GetComponent<UIImageComponent>().m_Texture = colour;
            m_Linear.GetComponent<UIImageComponent>().m_Texture = data;
            for (Entity panel : { m_Panel, m_Tiled })
                panel.GetComponent<UIPanelComponent>().m_BackgroundTexture = colour;
        }

        // Every widget must show the file. `tolerance` in 8-bit steps: a cooked texture's blocks are lossy.
        void CheckFrame(const char* source, int tolerance)
        {
            SCOPED_TRACE(source);
            RunFrames(3);
            std::vector<u8> pixels;
            u32 width = 0, height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, Width);
            ASSERT_EQ(height, Height);
            const sizet stride = static_cast<sizet>(width) * 4;
            ASSERT_EQ(pixels.size(), stride * height);
            const auto top = TopDown(pixels, stride);
            ASSERT_TRUE(WriteEvidence(TestRenderBackend::EvidenceName("UIImage") + GetParam().Name + "_" + source, top, width, height));

            const auto expectAt = [&](Entity widget, glm::vec2 offset, const Texel& colour, const char* what)
            {
                const auto at = widget.GetComponent<UIResolvedRectComponent>().m_Position + offset;
                ASSERT_TRUE(at.x >= 0.0f && at.y >= 0.0f && at.x < Width && at.y < Height) << widget.GetName();
                const auto* seen = top.data() + static_cast<sizet>(at.y) * stride + static_cast<sizet>(at.x) * 4;
                for (int c = 0; c < 3; ++c)
                {
                    EXPECT_NEAR(seen[c], colour[c], tolerance)
                        << widget.GetName() << ", " << what << ": shows (" << +seen[0] << ", " << +seen[1] << ", " << +seen[2] << "), the file has ("
                        << +colour[0] << ", " << +colour[1] << ", " << +colour[2] << ")";
                }
            };
            for (const auto& patch : Patches)
            {
                const glm::vec2 middle = glm::vec2(patch.At) + HalfBlock;
                for (Entity stretched : { m_Plain, m_Linear, m_Panel, m_InWorld })
                    expectAt(stretched, middle * stretched.GetComponent<UIResolvedRectComponent>().m_Size / static_cast<f32>(Side), patch.Colour, patch.Name);
                Texel half{};
                std::ranges::transform(patch.Colour, half.begin(), [](u8 value)
                                       { return static_cast<u8>(std::lround(value * 0.5f)); });
                expectAt(m_Tinted, middle * 2.0f, half, patch.Name);
                // The corners keep their size, and what lies between them is stretched.
                const auto sliced = [](int from, f32 length)
                { return from == 0 ? HalfBlock : (from == Side - Block ? length - HalfBlock : length * 0.5f); };
                expectAt(m_NineSlice, { sliced(patch.At.x, 160.0f), sliced(patch.At.y, 120.0f) }, patch.Colour, patch.Name);
                // The tiles start in the panel's middle and go right and down from there.
                expectAt(m_Tiled, glm::vec2(64.0f) + middle, patch.Colour, patch.Name);
            }
            expectAt(m_Flat, glm::vec2(32.0f), { 102, 153, 204 }, "its own colour");
        }
    };

    TEST_P(UIImageEvidenceTest, ShowsTheFileUprightInItsOwnColours)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = GetParam().Path;
        settings.EditorDebugDrawsEnabled = false;
        Renderer3D::ApplyRendererSettings();

        const ProjectIsolation::ScopedProjectRestore restore;
        const auto root = TempDir("ui-image");
        std::filesystem::create_directories(root / "Assets");
        ProjectConfig config;
        config.Name = "UIImage";
        config.AssetDirectory = "Assets";
        ASSERT_TRUE(Project::NewInMemory(root, config));
        auto editor = Ref<EditorAssetManager>::Create();
        editor->Initialize(false);
        Project::SetAssetManager(editor);
        const auto picturePath = root / "Assets" / "Picture.png";
        ASSERT_TRUE(WritePicture(picturePath));

        // The two variants a scene's slots ask for.
        const auto colour = editor->ImportTexture(picturePath, /*srgb=*/true);
        const auto data = editor->ImportTexture(picturePath, /*srgb=*/false);
        ASSERT_TRUE(colour && colour->IsLoaded() && data && data->IsLoaded());
        ASSERT_TRUE(colour->GetSpecification().SRGB);
        ASSERT_FALSE(data->GetSpecification().SRGB);
        const auto handle = colour->GetHandle();
        Show(colour, data);
        ASSERT_NO_FATAL_FAILURE(CheckFrame("Loose", 2));

        // A pack holds the colour variant because a scene in it names the picture in a widget's slot.
        const auto scenePath = root / "Assets" / "Picture.olo";
        {
            auto scene = Scene::Create();
            scene->CreateEntity("Picture").AddComponent<UIImageComponent>().m_Texture = colour;
            ASSERT_TRUE(SceneSerializer(scene).Serialize(scenePath));
        }
        ASSERT_NE(editor->ImportAsset(scenePath), AssetHandle(0));
        ASSERT_TRUE(editor->SerializeAssetRegistry());
        AssetPackBuilder::BuildSettings build;
        build.m_OutputPath = root / "Picture.olopack";
        build.m_IncludeScriptModule = false;
        std::atomic<f32> progress{ 0.0f };
        const auto built = AssetPackBuilder::BuildFromActiveProject(build, progress);
        ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;
        Show(nullptr, nullptr);
        editor->Shutdown();
        editor.Reset();
        ASSERT_TRUE(std::filesystem::remove(picturePath));

        auto runtime = Ref<RuntimeAssetManager>::Create(false);
        Project::SetAssetManager(runtime);
        ASSERT_TRUE(runtime->LoadAssetPack(build.m_OutputPath));
        const auto packedColour = runtime->GetSceneTexture(handle, true).As<Texture2D>();
        const auto packedData = runtime->GetSceneTexture(handle, false).As<Texture2D>();
        ASSERT_TRUE(packedColour && packedColour->IsLoaded() && packedData && packedData->IsLoaded());
        ASSERT_TRUE(packedColour->GetSpecification().SRGB);
        Show(packedColour, packedData);
        CheckFrame("Cooked", 6);
        Show(nullptr, nullptr);
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, UIImageEvidenceTest, ::testing::ValuesIn(ImagePaths),
                             [](const ::testing::TestParamInfo<ImagePath>& info)
                             { return std::string(info.param.Name); });

    // The Drift menu as it ships: its backdrop fills the screen and is the file, upright.
    class DriftMenuBackdropEvidence : public RendererAttachedTest
    {
      protected:
        static constexpr u32 Width = 1920, Height = 1080;

        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(Width, Height);
        }
    };

    TEST_F(DriftMenuBackdropEvidence, FillsTheScreenWithTheFile)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const ProjectIsolation::ScopedProjectRestore restore;
        const auto project = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "SandboxProject";
        ASSERT_TRUE(Project::Load(project / "Sandbox.oloproj"));
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(false);
            Project::SetAssetManager(manager);
        }
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(project / "Assets/Scenes/DriftMenu.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(Width, Height);
        scene->SetRenderingEnabled(true);
        EditorCamera camera(60.0f, 16.0f / 9.0f, 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(Width), static_cast<f32>(Height));
        RunEditorFramesOn(*scene, camera, 3);
        std::vector<u8> pixels;
        u32 width = 0, height = 0;
        ASSERT_TRUE(ReadbackComposite(pixels, width, height));
        ASSERT_TRUE(width == Width && height == Height);
        const auto top = TopDown(pixels, static_cast<sizet>(width) * 4);
        ASSERT_TRUE(WriteEvidence(TestRenderBackend::EvidenceName("DriftMenu") + "Forward", top, width, height));

        int fileWidth = 0, fileHeight = 0, channels = 0;
        const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> file{
            stbi_load((project / "Assets/Textures/DriftMenuBackground-v2.png").string().c_str(), &fileWidth, &fileHeight, &channels, 4), &stbi_image_free
        };
        ASSERT_TRUE(file);
        // The mean colour of a cell of the picture, in shares of its size.
        const auto mean = [](const u8* image, u32 w, u32 h, glm::vec2 from, glm::vec2 to)
        {
            glm::dvec3 sum(0.0);
            u32 count = 0;
            for (auto y = static_cast<u32>(from.y * static_cast<f32>(h)); y < static_cast<u32>(to.y * static_cast<f32>(h)); ++y)
            {
                for (auto x = static_cast<u32>(from.x * static_cast<f32>(w)); x < static_cast<u32>(to.x * static_cast<f32>(w)); ++x, ++count)
                {
                    const u8* texel = image + (static_cast<sizet>(y) * w + x) * 4;
                    sum += glm::dvec3(texel[0], texel[1], texel[2]);
                }
            }
            return sum / static_cast<f64>(std::max(count, 1u));
        };
        // The right half: the menu's words stand at the left.
        for (int row = 0; row < 10; ++row)
        {
            for (int column = 5; column < 10; ++column)
            {
                const glm::vec2 from = glm::vec2(column, row) * 0.1f, to = from + 0.1f;
                const auto seen = mean(top.data(), width, height, from, to);
                const auto wanted = mean(file.get(), static_cast<u32>(fileWidth), static_cast<u32>(fileHeight), from, to);
                for (int c = 0; c < 3; ++c)
                    EXPECT_NEAR(seen[c], wanted[c], 2.0) << "column " << column << ", row " << row << ", channel " << c;
            }
        }
    }
} // namespace OloEngine::Tests
