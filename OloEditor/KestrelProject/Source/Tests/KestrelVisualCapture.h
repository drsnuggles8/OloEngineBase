#pragma once

// The windowless render host of KESTREL's visual evidence tests (#2071, #1759), 1920x1080 unless a
// test asks for another size: an OpenGL context on a hidden 1x1 GLFW window, or a windowless Vulkan
// context, and a read of the UI composite into a PNG. Nothing is shown on screen and no display mode,
// monitor or window size is touched: the frames render into the renderer's own targets. One device
// per test process (run each test that uses it in its own process, as its env gate says).

#include "Kestrel/Presentation/LiftVisuals.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GraphicsContext.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/Scheduler.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#if OLO_WITH_VULKAN
#include "../../../../OloEngine/tests/Rendering/VulkanTestSupport.h"
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    inline constexpr u32 kCaptureWidth = 1920;
    inline constexpr u32 kCaptureHeight = 1080;

    struct VisualCaptureDevice
    {
#if OLO_WITH_VULKAN
        using Selection = OloEngine::Tests::ScopedVulkanRenderCommandSelection;
        std::optional<Selection> Backend;

        void SelectVulkan()
        {
            ASSERT_EQ(OloEngine::RendererAPI::GetAPI(), OloEngine::RendererAPI::API::OpenGL);
            Backend.emplace(Selection::BeforeFirstContext{});
        }
#endif
        GLFWwindow* Window = nullptr;
        OloEngine::Scope<OloEngine::GraphicsContext> Context;
        OloEngine::Ref<OloEngine::EditorAssetManager> Assets;
        OloEngine::Ref<OloEngine::AssetManagerBase> PrevAssets;
        bool Started = false;

        VisualCaptureDevice() = default;
        VisualCaptureDevice(const VisualCaptureDevice&) = delete;
        VisualCaptureDevice& operator=(const VisualCaptureDevice&) = delete;

        void Start(const bool vulkan, const char* title, const u32 width = kCaptureWidth, const u32 height = kCaptureHeight)
        {
            using namespace OloEngine;
            if (vulkan)
            {
#if OLO_WITH_VULKAN
                ASSERT_NO_FATAL_FAILURE(SelectVulkan());
                Context = GraphicsContext::CreateWindowless(width, height);
#else
                FAIL() << "Vulkan visual capture requested in a build without Vulkan";
#endif
            }
            else
            {
                ASSERT_TRUE(glfwInit());
                // Hidden: the context needs a window, nobody sees it.
                glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
                glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
                glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
                glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
                Window = glfwCreateWindow(1, 1, title, nullptr, nullptr);
                ASSERT_NE(Window, nullptr);
                Context = GraphicsContext::Create(Window);
            }
            ASSERT_TRUE(Context);
            Context->Init();
            Renderer::Init(RendererType::Renderer3D);
            Started = true;
            LowLevelTasks::FScheduler::Get().StartWorkers();
            Renderer3D::ResetSceneState();
            PrevAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            Assets = Ref<EditorAssetManager>::Create();
            Assets->InitializeReadOnly();
            Project::SetAssetManager(Assets);
        }

        ~VisualCaptureDevice()
        {
            using namespace OloEngine;
            if (Assets)
            {
                Assets->UnloadLoadedAssets();
                Assets->Shutdown();
                Project::RestoreActive(Project::GetActive(), PrevAssets);
                PrevAssets.Reset();
                Assets.Reset();
            }
            if (Started)
            {
                LowLevelTasks::FScheduler::Get().StopWorkers();
                Renderer::Shutdown();
            }
            Context.reset();
            if (Window)
            {
                glfwDestroyWindow(Window);
                glfwTerminate();
            }
        }

        // One frame: `draw` updates and renders the scene (Vulkan records it inside the context's
        // frame).
        template<typename F>
        void Frame(F&& draw)
        {
            if (!Context->DrivesFrameRendering())
                return draw();
            bool completed = false;
            Context->SetFrameRenderCallback([&](const OloEngine::GraphicsContext::FrameRenderTarget&)
                                            {
                draw();
                completed = true;
                return true; });
            Context->SwapBuffers();
            Context->SetFrameRenderCallback({});
            ASSERT_TRUE(completed);
        }
    };

    // Every part of every lift has its model. One that did not load leaves an empty batch with
    // its instances in place: a hole in the picture and an error in the log, no failure.
    inline void CheckLiftModels(OloEngine::Scene& scene, const LiftVisuals::World& lifts)
    {
        ASSERT_FALSE(lifts.SharedOwners.IsEmpty());
        for (const u64 owner : lifts.SharedOwners)
        {
            auto entity = scene.TryGetEntityWithUUID(OloEngine::UUID(owner));
            ASSERT_TRUE(entity);
            const auto& batch = entity->GetComponent<OloEngine::InstancedMeshComponent>();
            ASSERT_TRUE(batch.MeshSource) << entity->GetName();
            ASSERT_FALSE(batch.MeshSource->GetIndices().IsEmpty()) << entity->GetName();
        }
    }

    // The UI composite (the frame as the player sees it) as RGBA rows top-down, or nothing when it
    // could not be read.
    inline std::vector<u8> ReadUIComposite(const u32 width = kCaptureWidth, const u32 height = kCaptureHeight)
    {
        using namespace OloEngine;
        const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
        EXPECT_TRUE(target);
        if (!target)
            return {};
        EXPECT_EQ(target->GetSpecification().Width, width);
        EXPECT_EQ(target->GetSpecification().Height, height);
        if (target->GetSpecification().Width != width || target->GetSpecification().Height != height)
            return {};
        const u32 row = width * 4;
        std::vector<u8> pixels(static_cast<sizet>(row) * height);
        const bool read = RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(0), 0, RHI::Format::RGBA8UNorm, pixels.size(), pixels.data());
        EXPECT_TRUE(read);
        if (!read)
            return {};
        if (RHI::RenderTargetRowsAreBottomUp())
        {
            for (u32 y = 0; y < height / 2; ++y)
                std::swap_ranges(pixels.data() + static_cast<sizet>(row) * y, pixels.data() + static_cast<sizet>(row) * (y + 1),
                                 pixels.data() + static_cast<sizet>(row) * (height - 1 - y));
        }
        return pixels;
    }

    // Reads the UI composite and writes it to `file`. No PNG is written when it could not be read,
    // so a good screenshot is never overwritten by bytes that are not the frame. An empty `file` only reads.
    inline std::vector<u8> CaptureUIComposite(const std::filesystem::path& file, const u32 width = kCaptureWidth,
                                              const u32 height = kCaptureHeight)
    {
        const auto pixels = ReadUIComposite(width, height);
        if (pixels.empty() || file.empty())
            return pixels;
        std::filesystem::create_directories(file.parent_path());
        EXPECT_NE(stbi_write_png(file.string().c_str(), static_cast<int>(width), static_cast<int>(height), 4, pixels.data(), static_cast<int>(width * 4)), 0);
        return pixels;
    }

    // Pixels whose largest channel differs by more than 2, between two captures of one size.
    inline u64 DifferingPixels(const std::vector<u8>& a, const std::vector<u8>& b)
    {
        if (a.size() != b.size())
            return 0;
        u64 count = 0;
        for (sizet i = 0; i + 3 < a.size(); i += 4)
        {
            int m = 0;
            for (sizet c = 0; c < 3; ++c)
                m = std::max(m, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
            if (m > 2)
                ++count;
        }
        return count;
    }

    // Mean Rec. 709 luminance of a capture's pixels in [x0, x1) x [y0, y1).
    inline f64 MeanLuminance(const std::vector<u8>& pixels, const u32 x0, const u32 y0, const u32 x1, const u32 y1)
    {
        if (pixels.size() < static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4)
            return 0.0;
        f64 sum = 0.0;
        u64 count = 0;
        for (u32 y = y0; y < y1; ++y)
        {
            for (u32 x = x0; x < x1; ++x)
            {
                const sizet idx = (static_cast<sizet>(y) * kCaptureWidth + x) * 4;
                sum += 0.2126 * pixels[idx] + 0.7152 * pixels[idx + 1] + 0.0722 * pixels[idx + 2];
                ++count;
            }
        }
        return count > 0 ? sum / static_cast<f64>(count) : 0.0;
    }

    // A static model as the game draws a building: a mesh with its import settings' LOD chain. The
    // game's own building visuals need a running Application, which a capture does not have.
    inline void PlaceModel(OloEngine::Scene& scene, OloEngine::EditorAssetManager& assets, const std::string& file, glm::vec3 position, f32 yaw)
    {
        const auto handle = assets.GetAssetHandleFromFilePath(file);
        ASSERT_NE(static_cast<u64>(handle), 0u) << file;
        const auto model = OloEngine::AssetManager::GetAsset<OloEngine::MeshSource>(handle);
        ASSERT_TRUE(model) << file;
        auto entity = scene.CreateEntity(std::filesystem::path(file).stem().string());
        auto& transform = entity.GetComponent<OloEngine::TransformComponent>();
        transform.Translation = scene.AbsoluteToRebased(position);
        transform.SetRotation(glm::angleAxis(yaw, glm::vec3(0, 1, 0)));
        entity.AddComponent<OloEngine::MeshComponent>(model);
        (void)OloEngine::ModelImporter::EnsureAutoLODGroup(entity);
    }

    // Where a place on the mountain is in the picture, from the rays the picture is drawn with.
    inline std::optional<glm::vec2> PixelOf(const OloEngine::Scene& scene, const glm::vec3& absolute)
    {
        glm::vec3 eye{ 0.0f }, other{ 0.0f }, ahead{ 0.0f }, right{ 0.0f }, up{ 0.0f };
        if (!scene.RenderedCameraScreenToWorldRay({ 0.5f, 0.5f }, eye, ahead) || !scene.RenderedCameraScreenToWorldRay({ 1.0f, 0.5f }, other, right) ||
            !scene.RenderedCameraScreenToWorldRay({ 0.5f, 1.0f }, other, up))
            return {};
        const glm::vec3 to = scene.AbsoluteToRebased(absolute) - eye;
        const f32 depth = glm::dot(to, ahead);
        if (depth < 1.0f)
            return {};
        const glm::vec3 x = right / glm::dot(right, ahead) - ahead, y = up / glm::dot(up, ahead) - ahead, offset = to / depth - ahead;
        const glm::vec2 uv(0.5f + 0.5f * glm::dot(offset, x) / glm::dot(x, x), 0.5f + 0.5f * glm::dot(offset, y) / glm::dot(y, y));
        return glm::vec2(uv.x * static_cast<f32>(kCaptureWidth), (1.0f - uv.y) * static_cast<f32>(kCaptureHeight));
    }
} // namespace Kestrel::Tests
