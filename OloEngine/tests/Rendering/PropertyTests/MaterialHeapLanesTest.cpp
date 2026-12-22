#include "OloEnginePCH.h"

// OLO_TEST_LAYER: integration
// =============================================================================
// MaterialHeapLanesTest -- #2108, Vulkan material maps without the engine heap.
//
// Vulkan's material shaders sample through byte offsets into the backend's
// resource heap. The resolvers that produce those offsets used to ask the
// ENGINE descriptor heap (RHI::DescriptorHeap) for its backend. With that heap
// shut down, or its install refused, they answered "unsupported", and the
// OpenGL path wrote its null, 0, into every lane. Byte 0 of the resource heap
// is a descriptor the driver wrote for its own last copy: the draws sampled the
// last copied depth target, and once that image was freed the device was lost.
//
// The case draws a textured cube with the engine heap installed and again with
// it shut down. The two frames must be the same, and the backend must not have
// had to refuse a draw (VulkanRendererAPI::GetRefusedMaterialLaneCount), on
// every rendering path.
// =============================================================================

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanRendererAPI.h"
#endif

#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <vector>

namespace OloEngine::Tests
{
#if OLO_WITH_VULKAN
    namespace
    {
        constexpr u32 kWidth = 320;
        constexpr u32 kHeight = 180;

        // The engine's heap, shut down for a scope and put back as it was found.
        class ScopedEngineHeapShutdown
        {
          public:
            ScopedEngineHeapShutdown()
                : m_Backend(RHI::DescriptorHeap::Get().GetBackend()), m_Desc(RHI::DescriptorHeap::Get().GetDesc()),
                  m_Enabled(RHI::DescriptorHeap::Get().IsEnabled())
            {
                RHI::DescriptorHeap::Get().Shutdown();
            }
            ~ScopedEngineHeapShutdown()
            {
                RHI::DescriptorHeap::Get().Initialize(m_Desc, m_Backend);
                RHI::DescriptorHeap::Get().SetEnabled(m_Enabled);
            }
            ScopedEngineHeapShutdown(const ScopedEngineHeapShutdown&) = delete;
            ScopedEngineHeapShutdown& operator=(const ScopedEngineHeapShutdown&) = delete;

          private:
            RHI::IDescriptorHeapBackend* m_Backend;
            RHI::HeapDesc m_Desc;
            bool m_Enabled;
        };
    } // namespace

    class MaterialHeapLanesTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();
            auto& sun = scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
            sun.m_Direction = glm::normalize(glm::vec3(-0.3f, -0.5f, -0.8f));
            sun.m_Intensity = 1.5f; // low enough that the tone map keeps the hues apart

            // Two flat colours: sampled through any other descriptor, neither shows.
            constexpr u32 kSize = 8;
            std::array<u8, kSize * kSize * 4u> texels{};
            for (u32 y = 0; y < kSize; ++y)
            {
                for (u32 x = 0; x < kSize; ++x)
                {
                    u8* const texel = texels.data() + ((y * kSize) + x) * 4u;
                    const bool left = x < kSize / 2u;
                    texel[0] = left ? 255u : 0u;
                    texel[1] = 0u;
                    texel[2] = left ? 0u : 255u;
                    texel[3] = 255u;
                }
            }
            TextureSpecification spec;
            spec.Width = kSize;
            spec.Height = kSize;
            spec.Format = ImageFormat::RGBA8;
            spec.SRGB = true;
            spec.GenerateMips = false;
            m_Map = Texture2D::Create(spec);
            ASSERT_TRUE(m_Map);
            m_Map->SetData(texels.data(), static_cast<u32>(texels.size()));

            Entity cube = scene.CreateEntity("Textured");
            const Ref<Mesh> mesh = MeshPrimitives::CreateCube();
            ASSERT_TRUE(mesh);
            cube.AddComponent<MeshComponent>().m_MeshSource = mesh->GetMeshSource();
            auto& material = cube.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.9f);
            material.SetAlbedoMap(m_Map);
        }

        void Capture(std::vector<u8>& out)
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 100.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(glm::vec3(0.0f, 0.0f, 2.2f), 0.0f, 0.0f);
            RunEditorFrames(camera, 4u);
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(out, width, height));
            ASSERT_EQ(out.size(), static_cast<sizet>(width) * height * 4u);
        }

        // Pixels showing the map's left colour and its right one.
        [[nodiscard]] static std::array<u32, 2> CountMapColours(const std::vector<u8>& rgba)
        {
            std::array<u32, 2> count{};
            for (sizet i = 0; i + 3u < rgba.size(); i += 4u)
            {
                count[0] += rgba[i] > rgba[i + 2] + 60 ? 1u : 0u;
                count[1] += rgba[i + 2] > rgba[i] + 60 ? 1u : 0u;
            }
            return count;
        }

        Ref<Texture2D> m_Map;
    };

    TEST_F(MaterialHeapLanesTest, MaterialMapsSampleTheSameWithoutTheEngineHeap)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!TestRenderBackend::IsVulkanProcess())
            GTEST_SKIP() << "OpenGL binds material maps by texture unit; only Vulkan's shaders index a heap the engine heap "
                            "is not needed for";
        const auto& api = static_cast<const VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

        for (const auto [path, name] : { std::pair{ RenderingPath::Forward, "Forward" },
                                         std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                         std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            SCOPED_TRACE(name);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();

            const u64 refusedBefore = api.GetRefusedMaterialLaneCount();
            std::vector<u8> installed;
            ASSERT_NO_FATAL_FAILURE(Capture(installed));
            const auto shown = CountMapColours(installed);
            ASSERT_GT(shown[0], 1000u) << "the map is not on screen: there is nothing to compare";
            ASSERT_GT(shown[1], 1000u) << "the map is not on screen: there is nothing to compare";

            ASSERT_EQ(api.GetRefusedMaterialLaneCount(), refusedBefore) << "a draw was refused with the engine heap installed";
            std::vector<u8> without;
            {
                const ScopedEngineHeapShutdown shutdown;
                ASSERT_NO_FATAL_FAILURE(Capture(without));
            }
            EXPECT_EQ(api.GetRefusedMaterialLaneCount(), refusedBefore) << "a material block held offsets of no engine slot";
            ASSERT_EQ(without.size(), installed.size());
            u32 changed = 0;
            for (sizet i = 0; i < installed.size(); ++i)
                changed += std::abs(static_cast<int>(installed[i]) - static_cast<int>(without[i])) > 2 ? 1u : 0u;
            EXPECT_EQ(changed, 0u) << "the frame depends on the engine descriptor heap being installed";
        }
    }
#endif // OLO_WITH_VULKAN
} // namespace OloEngine::Tests
