#include "OloEnginePCH.h"

// OLO_TEST_LAYER: L8
// =============================================================================
// GroomSceneShadowVisualEvidenceTest — issue #1323, the pixels.
//
// Writes OloEditor/assets/tests/visual/GroomSceneShadow_<GL|Vulkan>_<Path>[_<Case>].png
// and the matching GroomSceneShadowOff_* controls. The filename carries the
// {backend} x {path} cell. Vulkan captures run in the windowless
// --olo-rhi=vulkan process (#1556).
//
// THE MASKS ARE DERIVED, NOT HAND-PLACED, and that is the design decision the
// file rests on. "The coat's shadow fell on the ground" and "the ground's
// shadow fell on the coat" are claims about two DISJOINT screen regions, and a
// hand-typed rectangle that drifts off the coat turns every assertion into a
// measurement of the background. So the coat's mask is obtained by toggling
// GroomComponent::m_RenderStrands and taking the pixels that moved — the coat
// IS where the coat is — and everything else is the scene.
//
// WHAT IS ASSERTED, as opposed to merely captured:
//
//   1. HAIR -> SCENE. With casting on, the SCENE region darkens. A caster
//      family that was never wired into the frame's directional technique
//      renders exactly like the control, and virtual-geometry-into-a-second-
//      shadow-technique.md is explicit that nothing else detects that.
//   2. SCENE -> HAIR. With receiving on, the COAT region darkens under an
//      occluder. A shader that declares the samplers and never reads them
//      renders exactly like the control too.
//   3. BOTH IN THE SAME FRAME. Criterion 4 says two separate captures do not
//      satisfy it, so the both-on capture is asserted to move BOTH masks —
//      against the same control, from the same camera.
//   4. THE ONE-TEXEL FLOOR IS WHAT MAKES IT CAST. With the floor at zero the
//      coat casts essentially nothing, because a 70 um strand crosses a cascade
//      texel centre essentially never. That is the measurement behind the
//      mechanism rather than an assertion that it is on.
//   5. A CASTER IS NOT SHADOWED BY ITS OWN CAST. Once this groom's widened
//      ribbons are in the cascade map, a strand sampling that map at its own
//      position is occluded by its own coat — and a shadow map is a BINARY
//      test on something that is not binary, so the coat goes BLACK rather
//      than merely darker. Measured at 0.22 mean luma against a 44.98 control
//      before the receiver offset was gated on CASTING rather than on the
//      density volume. A black coat is indistinguishable from a correct
//      silhouette (groom-coat-self-shadowing.md rule 10), which is why this is
//      an assertion and not a look.
//   6. BOTH DIRECTIONS SURVIVE MSAA, at the same order of magnitude. Hair is
//      sub-pixel geometry and the width floor is a coverage argument, so a
//      per-SAMPLE evaluation anywhere would move the effect with the sample
//      count. Measured on the deferred path, where MSAASampleCount actually
//      applies.
//   7. THE VIRTUAL SHADOW MAP CELL (#1523). The coat casts through the VSM's
//      clip levels, and a coat that MOVES leaves no silhouette behind in the
//      VSM's cached pages: the moved frame matches a from-scratch render.
//   8. THE BODY SHADOWS ITS OWN FUR, AND THE FUR STILL NOT ITSELF (#1533).
//      Lit from behind, the coat the camera sees is on the body's far side.
//      The strands sample the OPAQUE cascades at themselves, so the body
//      darkens them; the light-exit receiver they replace, re-created by a
//      fault lever, does not -- and with the body not casting, routing both
//      directions leaves the coat as lit as no routing at all.
//   9. A COAT CASTS THE SHARE ITS TEXELS NEED (#1533 E1). Thin enough for the
//      floor to dominate, a coat casts a prefix of a hashed strand order; the
//      prefix never adds shadow, keeps the whole cast's shadow to within a
//      tenth (no gaps between the kept strands), and a sixty-fourth of the coat
//      casts visibly less (the measurement can see the share).
//
// Classification: L8 / golden image (full GL pipeline + RGBA8 readback + PNG).
// These are EVIDENCE, not SSIM goldens; the contracts are the assertions and
// the PNGs exist so a reviewer can look at what they describe.
// =============================================================================

#include "../../TestOptions.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestPaths.h"
#include "TestTempDir.h"
#include "UniformSkyFixture.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomBuilder.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomCoatShadowTechnique.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <glad/gl.h>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 1280;
        constexpr u32 kHeight = 720;

        // A pixel is "on the coat" when toggling the strands moved it by more
        // than this. Well above the frame's own noise floor and well below the
        // change a strand makes against a mid-grey background.
        constexpr f64 kMaskThreshold = 6.0;

        [[nodiscard]] f64 Luma(const std::vector<u8>& frame, sizet i)
        {
            // Rec. 709 luma on the tone-mapped frame. Every claim below is a
            // RELATIVE comparison between two frames of the same scene from the
            // same camera, so the transfer function cancels well enough for a
            // direction and an ordering — which is all that is asserted. No
            // ratio of two tone-mapped means is taken.
            return (0.2126 * frame[i]) + (0.7152 * frame[i + 1]) + (0.0722 * frame[i + 2]);
        }

        /// Pixels the coat occupies, as a per-pixel mask over the frame.
        [[nodiscard]] std::vector<u8> DeriveMask(const std::vector<u8>& withCoat, const std::vector<u8>& without)
        {
            std::vector<u8> mask(withCoat.size() / 4u, 0u);
            if (withCoat.size() != without.size())
            {
                return mask;
            }
            for (sizet i = 0, p = 0; i + 3 < withCoat.size(); i += 4, ++p)
            {
                mask[p] = std::abs(Luma(withCoat, i) - Luma(without, i)) > kMaskThreshold ? 1u : 0u;
            }
            return mask;
        }

        [[nodiscard]] u32 CountMask(const std::vector<u8>& mask)
        {
            u32 count = 0;
            for (const u8 m : mask)
            {
                count += m;
            }
            return count;
        }

        /// Pixels the two frames disagree about, inside `mask` or outside it.
        ///
        /// BESIDE the mean rather than instead of it: the scene region is
        /// mostly untouched background, so a coat shadow that is unmistakable
        /// on screen moves the region MEAN by about one luma step. The count
        /// is what says how much of the ground actually changed, and the two
        /// together are what distinguish "a shadow landed" from "the exposure
        /// drifted".
        [[nodiscard]] u32 CountDifferingIn(const std::vector<u8>& frame, const std::vector<u8>& baseline,
                                           const std::vector<u8>& mask, bool inside)
        {
            if (frame.size() != baseline.size())
            {
                return 0;
            }
            u32 count = 0;
            for (sizet i = 0, p = 0; i + 3 < frame.size() && p < mask.size(); i += 4, ++p)
            {
                if ((mask[p] != 0u) != inside)
                {
                    continue;
                }
                if (std::abs(Luma(frame, i) - Luma(baseline, i)) > kMaskThreshold)
                {
                    ++count;
                }
            }
            return count;
        }

        /// Mean luma over the pixels `mask` selects (or over its complement).
        [[nodiscard]] f64 MeanLumaIn(const std::vector<u8>& frame, const std::vector<u8>& mask, bool inside)
        {
            f64 total = 0.0;
            u32 count = 0;
            for (sizet i = 0, p = 0; i + 3 < frame.size() && p < mask.size(); i += 4, ++p)
            {
                if ((mask[p] != 0u) == inside)
                {
                    total += Luma(frame, i);
                    ++count;
                }
            }
            return count > 0u ? total / static_cast<f64>(count) : 0.0;
        }
    } // namespace

    class GroomSceneShadowVisualEvidenceTest : public RendererAttachedTest
    {
      public:
        // Ported to the --olo-rhi=vulkan process (#1556).
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }
        AssetHandle m_GroomHandle = 0;
        Entity m_GroomEntity;
        Entity m_LightEntity;
        Entity m_OccluderEntity;
        Entity m_BodyEntity;
        Ref<TextureCubemap> m_BlackSky;

        // THE RENDERING PATH IS PROCESS-GLOBAL, and four cases here move it.
        // RendererStateListener restores it before the next test runs, but it
        // RECORDS the leak and --olo-strict-renderer-state fails on it — so a
        // fixture that changes it owns putting it back.
        RenderingPath m_RestorePath = RenderingPath::Forward;

        void SetUp() override
        {
            RendererAttachedTest::SetUp();
            m_RestorePath = Renderer3D::GetRendererSettings().Path;
        }

        void TearDown() override
        {
            Renderer3D::GetRendererSettings().Path = m_RestorePath;
            Renderer3D::ApplyRendererSettings();
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                std::error_code ec;
                const fs::path projectDir = TempDir("project");
                fs::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "failed to create temp project dir";
                {
                    std::ofstream proj(projectDir / "Evidence.oloproj");
                    proj << "Project:\n"
                            "  Name: GroomSceneShadowEvidence\n"
                            "  StartScene: \"\"\n"
                            "  AssetDirectory: \"Assets\"\n"
                            "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "Evidence.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false);
                Project::SetAssetManager(assetManager);
            }

            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();

            auto& rendererSettings = Renderer3D::GetRendererSettings();
            rendererSettings.EditorDebugDrawsEnabled = true;
            rendererSettings.ShowComponentGizmos = false;
            rendererSettings.ShowGrid = false;
            rendererSettings.ShowWorldAxisHelper = false;

            // ONE shadow-casting sun, from above and to the side, so both
            // directions land somewhere the camera can see: the coat's shadow
            // falls on the ground away from the camera, and the occluder's
            // falls across the coat's near side.
            {
                m_LightEntity = scene.CreateEntity("Sun");
                auto& tc = m_LightEntity.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(4.0f, 8.0f, 4.0f);
                auto& dl = m_LightEntity.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.45f, -0.78f, -0.44f));
                dl.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                dl.m_Intensity = 3.0f;
                dl.m_CastShadows = true;
            }

            // NO AMBIENT. These cases measure the direct light a shadow takes
            // away, and count a coat pixel in full shadow as black. With no
            // environment the ambient ladder ends at the flat fill, which the
            // coat takes like its body since #1618 and which no shadow removes;
            // a black sky puts body and coat on the IBL rung at zero irradiance.
            {
                Entity blackSky = scene.CreateEntity("BlackSky");
                // Inside a frame: the Vulkan process drops work recorded outside
                // one, and the IBL convolution of this cube map is such work.
                RunInFrame([this, blackSky]() mutable
                           {
                               m_BlackSky = MakeUniformSkyCubemap(glm::vec3(0.0f));
                               if (m_BlackSky)
                               {
                                   SetUniformSkyEnvironment(blackSky, m_BlackSky);
                               } });
                ASSERT_TRUE(m_BlackSky);
            }

            // A PALE ground, because it is the surface the coat's shadow has to
            // be visible on. A dark floor would satisfy "the frame changed"
            // while showing nothing.
            {
                Entity ground = scene.CreateEntity("Ground");
                auto& tc = ground.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
                tc.Scale = glm::vec3(24.0f, 1.0f, 24.0f);
                auto& mc = ground.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Plane;
                if (Ref<Mesh> mesh = MeshPrimitives::CreatePlane())
                {
                    mc.m_MeshSource = mesh->GetMeshSource();
                }
                auto& mat = ground.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.62f, 0.62f, 0.64f, 1.0f));
            }

            // A DARK body under the coat, so the coat is what the frame is
            // measuring rather than the sphere it grows on.
            {
                m_BodyEntity = scene.CreateEntity("Body");
                Entity body = m_BodyEntity;
                auto& tc = body.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 1.45f, 0.0f);
                tc.Scale = glm::vec3(0.98f);
                auto& mc = body.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Sphere;
                if (Ref<Mesh> mesh = MeshPrimitives::CreateSphere())
                {
                    mc.m_MeshSource = mesh->GetMeshSource();
                }
                auto& mat = body.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.06f, 0.055f, 0.05f, 1.0f));
            }

            // THE OCCLUDER, which is the scene -> hair half. A slab between the
            // sun and the coat, so a band of the coat is in shade while the rest
            // of it is in the open — which is what makes "a coat lit as if it
            // were in the open" a measurable claim rather than an impression.
            {
                m_OccluderEntity = scene.CreateEntity("Occluder");
                auto& tc = m_OccluderEntity.GetComponent<TransformComponent>();
                // SMALL AND HIGH, so it shades a BAND across the coat's upper
                // half and drops its own ground shadow behind the body, out of
                // the camera's view. A slab wide enough to shade the whole coat
                // also blankets the ground the coat's own shadow has to land
                // on, and a difference measured on ground that is already fully
                // shadowed saturates at zero -- which is how a working caster
                // reads as a broken one. Measured: at 3.2 x 3.2 the occluder's
                // square swallowed the coat's cast and left it a 1.09 mean-luma
                // sliver.
                tc.Translation = glm::vec3(1.15f, 4.6f, 1.15f);
                tc.Scale = glm::vec3(2.1f, 0.15f, 2.1f);
                auto& mc = m_OccluderEntity.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                if (Ref<Mesh> mesh = MeshPrimitives::CreateCube())
                {
                    mc.m_MeshSource = mesh->GetMeshSource();
                }
                auto& mat = m_OccluderEntity.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.25f, 0.25f, 0.28f, 1.0f));
            }

            Ref<GroomAsset> groom = BuildEvidenceGroom();
            ASSERT_TRUE(groom);
            m_GroomHandle = AssetManager::AddMemoryOnlyAsset<GroomAsset>(groom);
            ASSERT_NE(static_cast<u64>(m_GroomHandle), 0u);

            m_GroomEntity = scene.CreateEntity("Groom");
            {
                auto& tc = m_GroomEntity.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 1.45f, 0.0f);
            }
            auto& groomComponent = m_GroomEntity.AddComponent<GroomComponent>();
            groomComponent.m_Groom = m_GroomHandle;
            groomComponent.m_ShowPreview = false;
            groomComponent.m_RenderStrands = true;
            groomComponent.m_MaxRenderStrands = 6000;
            // The DETERMINISTIC tier: the stochastic one is noise by design, so
            // a pixel A/B would be measuring the dither rather than the shadow.
            groomComponent.m_CompositionMode = static_cast<u8>(GroomCompositionMode::OpaqueRibbon);
            groomComponent.m_StrandColor = glm::vec3(0.78f, 0.68f, 0.54f);

            // A fibre material, because the scene shadow attenuates LIGHTING
            // and #1246's neutral ramp has no lighting to attenuate.
            auto& fibre = m_GroomEntity.AddComponent<GroomFibreComponent>();
            fibre.m_Enabled = true;
            fibre.m_PigmentMode = static_cast<u8>(GroomFibrePigmentMode::Melanin);
            fibre.m_Eumelanin = 0.1f;
            fibre.m_Pheomelanin = 0.05f;
            // Bright enough that most of the coat clears the mask threshold
            // against the dark body underneath it. At 12 only the coat's lit
            // fringe registered and the derived mask was 2.3% of the frame.
            fibre.m_Intensity = 20.0f;

            // The coat's INTERNAL term (#1248), off by default here. The cases
            // that need it turn it on, because it is the other half of the
            // double-count boundary and mixing it into every capture would make
            // the two indistinguishable.
            auto& coat = m_GroomEntity.AddComponent<GroomCoatShadowComponent>();
            coat.m_Enabled = false;
            coat.m_Mode = static_cast<u8>(GroomCoatShadow::CoatShadowMode::AnisotropicDensityVolume);
            coat.m_Resolution = 64;
            coat.m_StepVoxels = 3.0f;

            // The scene-shadow routing itself (#1323), added with BOTH
            // directions off. Off is the control every capture is measured
            // against, and the component's own default is on — so this is the
            // fixture choosing its baseline, not the component's default.
            auto& sceneShadow = m_GroomEntity.AddComponent<GroomSceneShadowComponent>();
            sceneShadow.m_CastShadows = false;
            sceneShadow.m_ReceiveShadows = false;
            sceneShadow.m_ShadowWidthTexels = 1.0f;
        }

        static Ref<GroomAsset> BuildEvidenceGroom()
        {
            GroomBuilder builder;
            std::string reason;
            u16 group = 0;
            EXPECT_TRUE(builder.AddGroup("coat", group, reason)) << reason;

            constexpr u32 kStrands = 6000;
            constexpr u32 kPoints = 8;
            constexpr f32 kRadius = 1.0f;
            constexpr f32 kLength = 1.1f;
            constexpr f32 kGoldenAngle = 2.39996323f;

            for (u32 s = 0; s < kStrands; ++s)
            {
                const f32 t = (static_cast<f32>(s) + 0.5f) / static_cast<f32>(kStrands);
                const f32 cosTheta = 1.0f - t;
                const f32 sinTheta = std::sqrt(std::max(0.0f, 1.0f - (cosTheta * cosTheta)));
                const f32 phi = kGoldenAngle * static_cast<f32>(s);
                const glm::vec3 normal(sinTheta * std::cos(phi), cosTheta, sinTheta * std::sin(phi));
                const glm::vec3 root = normal * kRadius;

                std::vector<glm::vec3> points;
                std::vector<f32> widths;
                points.reserve(kPoints);
                widths.reserve(kPoints);
                for (u32 p = 0; p < kPoints; ++p)
                {
                    const f32 along = static_cast<f32>(p) / static_cast<f32>(kPoints - 1);
                    glm::vec3 point = root + (normal * (kLength * along));
                    point.y -= kLength * 0.75f * along * along;
                    points.push_back(point);
                    widths.push_back(0.006f * (1.0f - (0.8f * along)));
                }

                GroomCurveInput input;
                input.Points = points;
                input.Widths = widths;
                input.RootUV = { std::fmod(phi / (2.0f * 3.14159265f), 1.0f), t };
                input.GroupId = group;
                input.IsGuide = (s % 25u) == 0;
                EXPECT_TRUE(builder.AddCurve(input, reason)) << reason;
            }

            builder.SetName("SceneShadowEvidenceGroom");
            Ref<GroomAsset> groom = builder.Build(reason);
            EXPECT_TRUE(groom) << reason;
            if (groom)
            {
                EXPECT_TRUE(GroomCooker::Canonicalize(*groom, reason)) << reason;
            }
            return groom;
        }

        // ONE POSE for every capture a claim compares. Every claim here is a
        // difference between two frames, and backend-ab-needs-an-identical-camera
        // is the memory of inventing a defect by comparing two poses. A case
        // that looks from a second angle (#1592) moves it for ALL its frames.
        static constexpr glm::vec3 kFixtureEye{ 0.0f, 2.35f, 6.4f };
        static constexpr f32 kFixturePitch = 0.22f;
        glm::vec3 m_Eye = kFixtureEye;
        f32 m_Pitch = kFixturePitch;

        [[nodiscard]] EditorCamera MakeCamera(u32 width = kWidth, u32 height = kHeight) const
        {
            EditorCamera camera(60.0f, static_cast<f32>(width) / static_cast<f32>(height), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(width), static_cast<f32>(height));
            camera.SetPose(m_Eye, 0.0f, m_Pitch);
            return camera;
        }

        /// Frames from the capture pose with nothing read back, for a case that
        /// has to read a per-frame counter on a particular frame.
        void Step(u32 frames)
        {
            EditorCamera camera = MakeCamera();
            RunEditorFrames(camera, frames);
        }

        void Capture(const std::string& saveAs, std::vector<u8>& outPixels, u32 width = kWidth,
                     u32 height = kHeight)
        {
            EditorCamera camera = MakeCamera(width, height);
            RunEditorFrames(camera, 2);

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
            {
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            }
            if (!fb)
            {
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            }
            ASSERT_TRUE(fb) << "No composited framebuffer for '" << saveAs << "'";

            ReadbackRgba8(fb->GetColorAttachmentHandle(0), width, height, outPixels);
            ASSERT_EQ(outPixels.size(), static_cast<sizet>(width) * height * 4u);

            {
                const sizet rowBytes = static_cast<sizet>(width) * 4u;
                std::vector<u8> tmp(rowBytes);
                for (u32 y = 0; y < height / 2u; ++y)
                {
                    u8* top = outPixels.data() + (static_cast<sizet>(y) * rowBytes);
                    u8* bot = outPixels.data() + (static_cast<sizet>(height - 1u - y) * rowBytes);
                    std::memcpy(tmp.data(), top, rowBytes);
                    std::memcpy(top, bot, rowBytes);
                    std::memcpy(bot, tmp.data(), rowBytes);
                }
            }

            if (!saveAs.empty())
            {
                WriteEvidenceAt(saveAs, width, height, outPixels);
            }
        }

        static void WriteEvidenceAt(const std::string& name, u32 width, u32 height, const std::vector<u8>& pixels)
        {
            // RELATIVE, and that is load-bearing: the renderer's initialisation
            // leaves the process cwd inside OloEditor/, so a path that looks
            // like it lands in the repo root actually lands in the editor's
            // asset tree — which is where these belong.
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            ASSERT_FALSE(ec) << "Failed to create evidence dir '" << dir.string() << "': " << ec.message();
            const std::string path = (dir / (name + ".png")).string();
            const int wrote = ::stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                               pixels.data(), static_cast<int>(width) * 4);
            ASSERT_NE(wrote, 0) << "stbi_write_png failed to write '" << path << "'";
        }

        GroomSceneShadowComponent& Routing()
        {
            return m_GroomEntity.GetComponent<GroomSceneShadowComponent>();
        }
        GroomCoatShadowComponent& Coat()
        {
            return m_GroomEntity.GetComponent<GroomCoatShadowComponent>();
        }
        GroomComponent& Groom()
        {
            return m_GroomEntity.GetComponent<GroomComponent>();
        }
        /// Whether the sphere under the coat casts. Since #1533 it shadows the
        /// fur that grows on it, so a case measuring anything else stops it.
        void SetBodyCasts(bool casts)
        {
            m_BodyEntity.GetComponent<MaterialComponent>().m_Material.SetFlag(MaterialFlag::DisableShadowCasting,
                                                                              !casts);
        }

        // CASE 8's measurement under whichever light placeLight puts behind
        // the coat: the backlit frames with no routing, routed with the body
        // out of the map, routed with it, and through the coat-exit receiver
        // (the fault lever). opaqueMap names the copy that light samples.
        void RunBacklitBodyCase(const char* lightName, const std::string& tag, ShadowMap::OpaqueCopy opaqueMap,
                                const std::function<void()>& placeLight)
        {
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();

            GetScene().DestroyEntity(m_OccluderEntity);
            m_OccluderEntity = {};
            placeLight();

            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;
            const std::vector<u8> coatMask = DeriveCoatMask();
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            ASSERT_GT(CountMask(coatMask), 20000u) << "the backlit coat barely registers against the frame";

            // The no-shadow control, with the body not casting either.
            SetBodyCasts(false);
            std::vector<u8> control;
            Capture({}, control);

            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> noBodyCaster;
            Capture(tag + "NoBodyCaster", noBodyCaster);
            const GroomRenderPass* const groomPass = Renderer3D::GetGroomRenderPass();
            const u32 opaqueGrooms = groomPass == nullptr                        ? 0u
                                     : opaqueMap == ShadowMap::OpaqueCopy::Atlas ? groomPass->GetStats().GroomsShadowedByOpaqueAtlas
                                                                                 : groomPass->GetStats().GroomsShadowedByOpaqueCascades;

            SetBodyCasts(true);
            std::vector<u8> fixed;
            Capture(tag + "Body", fixed);

            // THE EQUIVALENCE: a coat that receives and does not cast samples
            // the FULL map at the strand -- a map with the body and no fur in
            // it, which is exactly what the opaque copy has to be. So the fixed
            // frame must match it on every coat pixel; a copy that missed the
            // texels the strands read, or held the fur, would not.
            Routing().m_CastShadows = false;
            std::vector<u8> receiveOnly;
            Capture({}, receiveOnly);
            Routing().m_CastShadows = true;

            // THE NEGATIVE CONTROL: the same frame through the old receiver.
            struct FaultRestore
            {
                ~FaultRestore()
                {
                    Levers::SetFaultGroomShadowAtCoatExit(false);
                }
            } faultRestore;
            Levers::SetFaultGroomShadowAtCoatExit(true);
            std::vector<u8> atExit;
            Capture(tag + "BodyAtCoatExit", atExit);
            Levers::SetFaultGroomShadowAtCoatExit(false);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            // PER PIXEL, not the coat's mean: the coat grows on the upper half of
            // the sphere and its crown faces the sun, so only a band of it is on
            // the body's far side, and the engine's soft shadow spreads that band's
            // edge over a wide penumbra that the tone curve compresses further. The
            // body's shadow is three claims about the pixels it touches: it only
            // ever REMOVES light, where it is full the fur goes BLACK (nothing else
            // lights this scene), and over its whole footprint the fur keeps well
            // under the light it had. Measured at the time of writing: 7832 coat
            // pixels changed, 3 of them brighter; 1355 went from lit to black; the
            // changed pixels kept 0.66 of their luma.
            u32 bodyTouched = 0;
            u32 bodyBrightened = 0;
            u32 litToBlack = 0;
            f64 touchedFixed = 0.0;
            f64 touchedAtExit = 0.0;
            for (sizet i = 0, px = 0; i + 3 < fixed.size() && px < coatMask.size(); i += 4, ++px)
            {
                if (coatMask[px] == 0u)
                {
                    continue;
                }
                const f64 withFix = Luma(fixed, i);
                const f64 throughExit = Luma(atExit, i);
                if (std::abs(withFix - throughExit) <= kMaskThreshold)
                {
                    continue;
                }
                ++bodyTouched;
                bodyBrightened += withFix > throughExit ? 1u : 0u;
                litToBlack += (withFix < 10.0 && throughExit > 50.0) ? 1u : 0u;
                touchedFixed += withFix;
                touchedAtExit += throughExit;
            }
            const f64 touchedRatio = touchedAtExit > 0.0 ? touchedFixed / touchedAtExit : 1.0;
            const u32 coatPixels = CountMask(coatMask);
            // The two frames the negative control and the double-count check
            // compare, per pixel for the same reason.
            const u32 exitMovedByBody = CountDifferingIn(atExit, noBodyCaster, coatMask, /*inside=*/true);
            const u32 routingMovedCoat = CountDifferingIn(noBodyCaster, control, coatMask, /*inside=*/true);
            const u32 copyDiffersFromFurlessMap = CountDifferingIn(fixed, receiveOnly, coatMask, /*inside=*/true);
            std::printf("[groom-scene-shadow] %-9s %u coat px | the body touched %u (%u brighter, %u lit -> black), "
                        "keeping %.3f of their luma | through the coat exit the body moved %u px (negative control) | "
                        "routing with no body caster moved %u px | %u groom(s) on the opaque copy\n",
                        lightName, coatPixels, bodyTouched, bodyBrightened, litToBlack, touchedRatio, exitMovedByBody,
                        routingMovedCoat, opaqueGrooms);
            std::printf("[groom-scene-shadow] %-9s the opaque copy against the furless full map: %u coat px differ\n",
                        lightName, copyDiffersFromFurlessMap);

            ASSERT_GT(MeanLumaIn(control, coatMask, true), 10.0)
                << "the backlit control coat is already almost black, so this case cannot measure a shadow on it";
            EXPECT_GT(opaqueGrooms, 0u) << "no groom sampled the opaque copy of the " << lightName
                                        << "'s map, so the frames below measured the light-exit receiver twice";

            // THE SENSITIVITY CHECK FIRST: the old receiver must NOT see the body,
            // or the darkening asserted next could come from something else.
            ASSERT_LT(exitMovedByBody, coatPixels / 100u)
                << "through the light-exit receiver the body casting moved the coat anyway, so this case cannot tell "
                   "the fix from the defect it replaces";

            EXPECT_GT(bodyTouched, coatPixels / 5u)
                << "the body's shadow reached too little of the coat to be the far side of the body";
            EXPECT_LT(bodyBrightened, bodyTouched / 100u)
                << "the body BRIGHTENED coat pixels: an occluder can only remove light";
            EXPECT_GT(litToBlack, coatPixels / 50u)
                << "no coat pixel in the body's full shadow went black: the body still lets its sun through";
            EXPECT_LT(touchedRatio, 0.8)
                << "where the body's shadow falls the coat kept almost all of its light";

            // AND THE FUR STILL NOT ITSELF: with the body out of the map, routing
            // both directions must leave the coat exactly as lit as no routing. Its
            // own strands in the map would take it to black (case 5's 0.22 luma).
            EXPECT_LT(copyDiffersFromFurlessMap, coatPixels / 100u)
                << "the coat sampling the opaque copy is not the coat sampling a map with no fur in it: the copy missed "
                   "the texels the strands read, or holds the fur";
            EXPECT_LT(routingMovedCoat, coatPixels / 100u)
                << "with nothing but its own strands to shadow it, routing moved the coat: the opaque cascades hold "
                   "the fur, which counts the coat twice";
        }

        // ── #1533: one coat's fur shadows another coat ─────────────────────
        //
        // A second, smaller coat between the light and the first, casting, and
        // nothing else to shadow the first: the occluder goes and the body
        // does not cast. The first coat samples the opaque copies at its
        // strands, which cannot hold the second coat's fur, and the full map
        // at its light-exit point, which does. Judged on the first coat's
        // pixels the second does not cover on screen: with the second coat
        // casting, a band of the first darkens and nothing brightens; with its
        // casting off, the first coat is as lit as with no second coat at all;
        // and the negative control (OLO_FAULT_GROOM_NO_OTHER_FUR, the opaque
        // copy alone) takes the band away again.
        void RunCoatOverCoatCase(const char* lightName, const std::string& tag, const glm::vec3& travels,
                                 ShadowMap::OpaqueCopy opaqueMap, const std::function<void()>& placeLight)
        {
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();
            GetScene().DestroyEntity(m_OccluderEntity);
            m_OccluderEntity = {};
            SetBodyCasts(false);
            placeLight();

            // The second coat: the first's asset and look, a little under half
            // its size, 2.9 m back toward the light from the first's centre.
            Entity upper = GetScene().CreateEntity("UpperGroom");
            {
                auto& tc = upper.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 1.45f, 0.0f) - (travels * 2.9f);
                tc.Scale = glm::vec3(0.45f);
            }
            auto& upperGroom = upper.AddComponent<GroomComponent>();
            upperGroom = Groom();
            auto& upperFibre = upper.AddComponent<GroomFibreComponent>();
            upperFibre = m_GroomEntity.GetComponent<GroomFibreComponent>();
            auto& upperRouting = upper.AddComponent<GroomSceneShadowComponent>();
            upperRouting.m_CastShadows = false;
            upperRouting.m_ReceiveShadows = false;
            upperRouting.m_ShadowWidthTexels = 1.0f;

            // The first coat's footprint with no second coat, and the second
            // coat's own footprint (not casting, so toggling it moves only its
            // own pixels); the judged pixels are the first's minus the second's.
            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;
            upperGroom.m_RenderStrands = false;
            const std::vector<u8> firstMask = DeriveCoatMask();
            upperGroom.m_RenderStrands = true;
            std::vector<u8> withUpper;
            Capture({}, withUpper);
            upperGroom.m_RenderStrands = false;
            std::vector<u8> withoutUpper;
            Capture({}, withoutUpper);
            upperGroom.m_RenderStrands = true;
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const std::vector<u8> upperMask = DeriveMask(withUpper, withoutUpper);
            std::vector<u8> judged(firstMask.size(), 0u);
            for (sizet p = 0; p < judged.size() && p < upperMask.size(); ++p)
            {
                judged[p] = (firstMask[p] != 0u && upperMask[p] == 0u) ? 1u : 0u;
            }
            const u32 judgedPixels = CountMask(judged);
            ASSERT_GT(judgedPixels, 20000u) << "too little of the first coat is left once the second coat's pixels go";

            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            upperGroom.m_RenderStrands = false;
            std::vector<u8> noUpper;
            Capture({}, noUpper);
            upperGroom.m_RenderStrands = true;
            std::vector<u8> upperQuiet;
            Capture(tag + "UpperNotCasting", upperQuiet);
            upperRouting.m_CastShadows = true;
            std::vector<u8> upperCasts;
            Capture(tag + "UpperCasts", upperCasts);
            const GroomRenderPass* const groomPass = Renderer3D::GetGroomRenderPass();
            const u32 opaqueGrooms = groomPass == nullptr                        ? 0u
                                     : opaqueMap == ShadowMap::OpaqueCopy::Atlas ? groomPass->GetStats().GroomsShadowedByOpaqueAtlas
                                                                                 : groomPass->GetStats().GroomsShadowedByOpaqueCascades;
            struct FaultRestore
            {
                ~FaultRestore()
                {
                    Levers::SetFaultGroomNoOtherFur(false);
                }
            } faultRestore;
            Levers::SetFaultGroomNoOtherFur(true);
            std::vector<u8> faulted;
            Capture(tag + "UpperCastsOpaqueCopyAlone", faulted);
            Levers::SetFaultGroomNoOtherFur(false);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            u32 touched = 0;
            u32 brightened = 0;
            f64 touchedCasting = 0.0;
            f64 touchedQuiet = 0.0;
            for (sizet i = 0, px = 0; i + 3 < upperCasts.size() && px < judged.size(); i += 4, ++px)
            {
                if (judged[px] == 0u)
                {
                    continue;
                }
                const f64 casting = Luma(upperCasts, i);
                const f64 quiet = Luma(upperQuiet, i);
                if (std::abs(casting - quiet) <= kMaskThreshold)
                {
                    continue;
                }
                ++touched;
                brightened += casting > quiet ? 1u : 0u;
                touchedCasting += casting;
                touchedQuiet += quiet;
            }
            const f64 kept = touchedQuiet > 0.0 ? touchedCasting / touchedQuiet : 1.0;
            const u32 quietMoved = CountDifferingIn(upperQuiet, noUpper, judged, /*inside=*/true);
            const u32 faultMoved = CountDifferingIn(faulted, upperQuiet, judged, /*inside=*/true);
            std::printf("[groom-scene-shadow] %-9s coat over coat: %u judged px | the second coat's shadow touched %u (%u "
                        "brighter), keeping %.3f of their luma | not casting it moved %u | the opaque copy alone moved "
                        "%u (negative control) | %u groom(s) on the opaque copy\n",
                        lightName, judgedPixels, touched, brightened, kept, quietMoved, faultMoved, opaqueGrooms);

            EXPECT_GT(opaqueGrooms, 0u) << "no groom sampled the opaque copy of the " << lightName
                                        << "'s map, so this case measured the light-exit receiver alone";
            ASSERT_LT(faultMoved, judgedPixels / 100u)
                << "through the opaque copy alone the second coat shadowed the first anyway, so this case cannot tell "
                   "the fix from the gap it closes";
            EXPECT_LT(quietMoved, judgedPixels / 100u)
                << "a second coat that does not cast changed the first coat's light";
            EXPECT_GT(touched, judgedPixels / 50u) << "the second coat's fur shadowed almost none of the first coat";
            EXPECT_LT(brightened, std::max(touched / 100u, 1u)) << "a coat's shadow BRIGHTENED the coat under it";
            EXPECT_LT(kept, 0.85) << "where the second coat's shadow falls the first coat kept almost all of its light";
        }

        // ── The short-fur patch the near-occluder cases share ──────────────
        //
        // Short fur, nearly upright, over a 30 cm square of a slab that is the
        // BODY here (so SetBodyCasts switches it), a 1 mm strip `gap` above the
        // fur tips running along the view, and nothing else: the sphere and the
        // occluder go, and the light is the case's own.
        static constexpr f32 kShortFurSkin = 2.0f;     // the slab's top
        static constexpr f32 kShortFurLength = 0.004f; // short fur

        void BuildShortFurUnderAStrip(f32 gap, f32 stripWidth, Entity& outStrip)
        {
            Scene& scene = GetScene();
            scene.DestroyEntity(m_OccluderEntity);
            m_OccluderEntity = {};
            scene.DestroyEntity(m_BodyEntity);
            const auto cube = [&](const char* name, const glm::vec3& centre, const glm::vec3& size, const glm::vec4& colour)
            {
                Entity entity = scene.CreateEntity(name);
                auto& tc = entity.GetComponent<TransformComponent>();
                tc.Translation = centre;
                tc.Scale = size;
                auto& mc = entity.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                if (Ref<Mesh> mesh = MeshPrimitives::CreateCube())
                {
                    mc.m_MeshSource = mesh->GetMeshSource();
                }
                entity.AddComponent<MaterialComponent>().m_Material.SetBaseColorFactor(colour);
                return entity;
            };
            m_BodyEntity = cube("Slab", { 0.0f, kShortFurSkin - 0.01f, 0.0f }, { 0.6f, 0.02f, 0.6f },
                                { 0.06f, 0.055f, 0.05f, 1.0f });
            outStrip = cube("Strip", { 0.0f, kShortFurSkin + kShortFurLength + gap + 0.0005f, 0.0f },
                            { stripWidth, 0.001f, 0.5f }, { 0.25f, 0.25f, 0.28f, 1.0f });

            GroomBuilder builder;
            std::string reason;
            u16 group = 0;
            ASSERT_TRUE(builder.AddGroup("patch_undercoat", group, reason)) << reason;
            constexpr u32 kSide = 80;
            for (u32 i = 0; i < kSide * kSide; ++i)
            {
                const f32 jx = static_cast<f32>((i * 2654435761u) % 1000u) / 1000.0f;
                const f32 jz = static_cast<f32>((i * 40503u + 17u) % 1000u) / 1000.0f;
                const glm::vec3 root{ -0.15f + 0.3f * (static_cast<f32>(i % kSide) + jx) / kSide, kShortFurSkin,
                                      -0.15f + 0.3f * (static_cast<f32>(i / kSide) + jz) / kSide };
                const glm::vec3 lean = glm::normalize(glm::vec3(0.2f * (jx - 0.5f), 1.0f, 0.2f * (jz - 0.5f)));
                std::array<glm::vec3, 4> points{};
                std::array<f32, 4> widths{};
                for (u32 p = 0; p < 4u; ++p)
                {
                    points[p] = root + lean * (kShortFurLength * static_cast<f32>(p) / 3.0f);
                    widths[p] = 3.0e-4f;
                }
                GroomCurveInput input;
                input.Points = points;
                input.Widths = widths;
                input.GroupId = group;
                ASSERT_TRUE(builder.AddCurve(input, reason)) << reason;
            }
            builder.SetName("ShortFurPatch");
            Ref<GroomAsset> patch = builder.Build(reason);
            ASSERT_TRUE(patch) << reason;
            Groom().m_Groom = AssetManager::AddMemoryOnlyAsset<GroomAsset>(patch);
            Groom().m_MaxRenderStrands = kSide * kSide;
            m_GroomEntity.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f);
        }

        // A close spot 1.5 m from the patch, `towardsLight` from it, in place
        // of the sun.
        void PlaceShortFurSpot(const glm::vec3& towardsLight)
        {
            Scene& scene = GetScene();
            scene.DestroyEntity(m_LightEntity);
            m_LightEntity = scene.CreateEntity("Spot");
            const glm::vec3 travels = -glm::normalize(towardsLight);
            m_LightEntity.GetComponent<TransformComponent>().Translation =
                glm::vec3(0.0f, kShortFurSkin, 0.0f) - (travels * 1.5f);
            auto& spot = m_LightEntity.AddComponent<SpotLightComponent>();
            spot.m_Direction = travels;
            spot.m_Color = glm::vec3(1.0f);
            spot.m_Intensity = 40.0f;
            spot.m_Range = 5.0f;
            spot.m_InnerCutoff = 9.0f;
            spot.m_OuterCutoff = 12.0f;
            spot.m_CastShadows = true;
        }

        // The patch's own pose: just above the fur tips, below the strip, along
        // it, so the band of fur under the strip is a stripe nothing hides.
        void CaptureAlongTheStrip(const std::string& saveAs, std::vector<u8>& out)
        {
            EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.01f, 100.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, kShortFurSkin + kShortFurLength + 0.002f, 0.22f }, 0.0f, 0.06f);
            RunEditorFrames(camera, 2);
            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
            {
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            }
            ASSERT_TRUE(fb);
            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, out);
            const sizet rowBytes = static_cast<sizet>(kWidth) * 4u;
            std::vector<u8> row(rowBytes);
            for (u32 y = 0; y < kHeight / 2u; ++y)
            {
                u8* top = out.data() + (static_cast<sizet>(y) * rowBytes);
                u8* bottom = out.data() + (static_cast<sizet>(kHeight - 1u - y) * rowBytes);
                std::memcpy(row.data(), top, rowBytes);
                std::memcpy(top, bottom, rowBytes);
                std::memcpy(bottom, row.data(), rowBytes);
            }
            if (!saveAs.empty())
            {
                WriteEvidenceAt(saveAs, kWidth, kHeight, out);
            }
        }

        // The patch's fur pixels from its pose: the frame with the strands
        // against the frame without them.
        u32 ShortFurMask(std::vector<u8>& outMask)
        {
            std::vector<u8> withFur;
            std::vector<u8> without;
            CaptureAlongTheStrip({}, withFur);
            Groom().m_RenderStrands = false;
            CaptureAlongTheStrip({}, without);
            Groom().m_RenderStrands = true;
            if (::testing::Test::HasFatalFailure())
            {
                return 0u;
            }
            outMask = DeriveMask(withFur, without);
            const u32 pixels = CountMask(outMask);
            EXPECT_GT(pixels, 5000u) << "the short fur barely registers from this pose";
            return pixels;
        }

        // The strip's shadow on the fur: captured with it casting and not, and
        // the fur pixels it darkens and brightens. Returns the frame without it.
        std::vector<u8> StripShadow(Entity strip, const std::vector<u8>& coatMask, const std::string& tag, u32& darkened,
                                    u32& brightened)
        {
            auto& material = strip.GetComponent<MaterialComponent>().m_Material;
            material.SetFlag(MaterialFlag::DisableShadowCasting, true);
            std::vector<u8> without;
            CaptureAlongTheStrip(tag + "Off", without);
            material.SetFlag(MaterialFlag::DisableShadowCasting, false);
            std::vector<u8> with;
            CaptureAlongTheStrip(tag, with);
            darkened = 0;
            brightened = 0;
            for (sizet i = 0, p = 0; i + 3 < with.size() && i + 3 < without.size() && p < coatMask.size(); i += 4, ++p)
            {
                if (coatMask[p] == 0u)
                {
                    continue;
                }
                const f64 delta = Luma(with, i) - Luma(without, i);
                darkened += delta < -kMaskThreshold ? 1u : 0u;
                brightened += delta > kMaskThreshold ? 1u : 0u;
            }
            return without;
        }

        // ── #1533: under the VSM a casting coat sees an occluder just past it ──
        //
        // The VSM answers a casting coat at its light-exit point, as the
        // cascades' fallback does. It used to bias every receiver by its own
        // constants (5 cm of depth and 2 cm of offset for the sun, 2 cm and 2 cm
        // for a lamp), which skipped every occluder within a few centimetres of
        // it; it now takes the light's bias in its own texels, as the cascades
        // and the atlas do (VirtualShadowResources.glsl). A strip 2.5 cm past
        // the short fur's tips, the coat casting so its lookup is the exit point:
        //
        //   * under the cascades, the reference: the strip darkens a band;
        //   * under the VSM: the same band darkens;
        //   * under the VSM with the light's bias at the old 7 cm reach
        //     (`oldReach`), the negative control: the strip shadows none of it,
        //     or this case could not see the defect;
        //   * and the acne check: without the strip, the coat under the light's
        //     bias is no darker than under the old reach -- its own fur in the
        //     VSM does not shadow its exit point.
        void RunVsmNearOccluderCase(const char* lightName, const std::string& tag, const std::function<void()>& placeLight,
                                    const std::function<void(bool)>& oldReach)
        {
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();
            const auto setVsm = [](bool enabled)
            {
                auto& shadowMap = Renderer3D::GetShadowMap();
                ShadowSettings settings = shadowMap.GetSettings();
                settings.VSM.Enabled = enabled;
                shadowMap.SetSettings(settings);
                return shadowMap.IsVirtualShadowMapActive() == enabled;
            };
            struct Restore
            {
                std::function<bool(bool)> Set;
                std::function<void(bool)> Reach;
                ~Restore()
                {
                    Reach(false);
                    (void)Set(false);
                }
            } restore{ setVsm, oldReach };

            Entity strip;
            BuildShortFurUnderAStrip(0.025f, 0.06f, strip);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            placeLight();
            SetBodyCasts(false); // the strip is the only thing that can shadow the fur
            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> coatMask;
            const u32 coatPixels = ShortFurMask(coatMask);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            u32 cascadesDark = 0;
            u32 cascadesBright = 0;
            (void)StripShadow(strip, coatMask, tag + "Cascades", cascadesDark, cascadesBright);
            if (!setVsm(true))
            {
                GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
            }
            u32 vsmDark = 0;
            u32 vsmBright = 0;
            const std::vector<u8> vsmOff = StripShadow(strip, coatMask, tag + "Vsm", vsmDark, vsmBright);
            oldReach(true);
            u32 faultDark = 0;
            u32 faultBright = 0;
            const std::vector<u8> faultOff = StripShadow(strip, coatMask, tag + "VsmOldReach", faultDark, faultBright);
            oldReach(false);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            u32 darkerUnderTheSmallerBias = 0;
            for (sizet i = 0, p = 0; i + 3 < vsmOff.size() && i + 3 < faultOff.size() && p < coatMask.size(); i += 4, ++p)
            {
                darkerUnderTheSmallerBias +=
                    coatMask[p] != 0u && Luma(vsmOff, i) - Luma(faultOff, i) < -kMaskThreshold ? 1u : 0u;
            }
            std::printf("[groom-scene-shadow] %-9s VSM near occluder: %u fur px | the strip darkened %u under the "
                        "cascades, %u under the VSM, %u under the VSM at the old 7 cm reach (negative control) | "
                        "%u brighter | %u fur px darker under the light's bias without the strip\n",
                        lightName, coatPixels, cascadesDark, vsmDark, faultDark,
                        cascadesBright + vsmBright + faultBright, darkerUnderTheSmallerBias);
            std::fflush(stdout);

            ASSERT_GT(cascadesDark, coatPixels / 40u)
                << "the cascades' strip shadow, the reference, darkened almost none of the fur";
            ASSERT_LT(faultDark, coatPixels / 100u)
                << "at the old 7 cm reach the VSM saw the strip anyway, so this case cannot tell the fix from the "
                   "gap it closes";
            EXPECT_GT(vsmDark, cascadesDark / 2u)
                << "under the VSM a strip 2.5 cm past the coat shadowed far less of it than under the cascades";
            EXPECT_LT(vsmBright, std::max(vsmDark / 100u, 1u)) << "an occluder can only remove light";
            EXPECT_LT(darkerUnderTheSmallerBias, coatPixels / 100u)
                << "under the light's bias the coat's own fur in the VSM shadowed its exit point: acne";
        }

        // ── #1592: a lamp the VSM serves casts the coat's shadow ───────────
        //
        // Until #1592 a groom reached the VSM's clip levels and the shadow atlas
        // but never the VSM's local-light LAYERS, so with LocalLights on (the
        // default) a lamp cast no coat shadow at all. The reference is the ATLAS
        // route: the VSM on with LocalLights off, the same lamp and the same
        // coat. The sun goes, so the lamp is the only shadowed light; the
        // occluder goes and the body does not cast, so the coat is the only
        // caster the frames toggle.
        enum class Lamp
        {
            Point,
            Spot,
        };
        static constexpr glm::vec3 kCoatCentre{ 0.0f, 1.45f, 0.0f };
        // Behind the coat, to its left and above it, so the coat's shadow falls
        // on the ground in front of it and to its right, where the camera sees
        // it. From the coat this is mostly the point light's -Y face, and the
        // coat's box reaches into its +Z face as well.
        static constexpr glm::vec3 kLampPosition{ -1.5f, 4.5f, -2.5f };

        void PlaceLamp(Lamp lamp)
        {
            Scene& scene = GetScene();
            scene.DestroyEntity(m_LightEntity);
            if (m_OccluderEntity)
            {
                scene.DestroyEntity(m_OccluderEntity);
                m_OccluderEntity = {};
            }
            m_LightEntity = scene.CreateEntity(lamp == Lamp::Point ? "PointLamp" : "SpotLamp");
            m_LightEntity.GetComponent<TransformComponent>().Translation = kLampPosition;
            if (lamp == Lamp::Point)
            {
                auto& point = m_LightEntity.AddComponent<PointLightComponent>();
                point.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                point.m_Intensity = 80.0f;
                point.m_Range = 14.0f;
                point.m_CastShadows = true;
            }
            else
            {
                auto& spot = m_LightEntity.AddComponent<SpotLightComponent>();
                spot.m_Direction = glm::normalize(kCoatCentre - kLampPosition);
                spot.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                spot.m_Intensity = 80.0f;
                spot.m_Range = 14.0f;
                spot.m_InnerCutoff = 26.0f;
                spot.m_OuterCutoff = 32.0f;
                spot.m_CastShadows = true;
            }
        }

        // Process-wide shadow settings; every case restores them on exit.
        static bool SetVsm(bool enabled, bool localLights)
        {
            auto& shadowMap = Renderer3D::GetShadowMap();
            ShadowSettings settings = shadowMap.GetSettings();
            settings.VSM.Enabled = enabled;
            settings.VSM.LocalLights = localLights;
            shadowMap.SetSettings(settings);
            return shadowMap.IsVirtualShadowMapActive() == enabled;
        }
        struct ShadowSettingsRestore
        {
            ShadowSettings Saved = Renderer3D::GetShadowMap().GetSettings();
            ~ShadowSettingsRestore()
            {
                Levers::SetFaultSkipGroomVsmLocalLayers(false);
                Levers::SetFaultSkipGroomVsmInvalidation(false);
                Renderer3D::GetShadowMap().SetSettings(Saved);
            }
        };

        // The coat's shadow through the technique in force: casting off, then
        // on. Off first, so the cast is an ARRIVAL the VSM invalidates for.
        struct LampShadow
        {
            std::vector<u8> Control;
            std::vector<u8> Cast;
            GroomShadowCasterStats Stats;
        };
        LampShadow CaptureLampShadow(const std::string& cell)
        {
            LampShadow out;
            Routing().m_CastShadows = false;
            Capture("GroomSceneShadowOff_" + cell, out.Control);
            Routing().m_CastShadows = true;
            Capture("GroomSceneShadow_" + cell, out.Cast);
            out.Stats = CasterStats();
            return out;
        }

        // The scene pixels (off the coat) `cast` is darker than `control` at,
        // and how much darker in all.
        static std::vector<u8> Darkened(const std::vector<u8>& cast, const std::vector<u8>& control,
                                        const std::vector<u8>& coatMask, f64& darkening, u32& brightened)
        {
            std::vector<u8> out(coatMask.size(), 0u);
            darkening = 0.0;
            brightened = 0;
            for (sizet i = 0, p = 0; i + 3 < cast.size() && i + 3 < control.size() && p < coatMask.size(); i += 4, ++p)
            {
                if (coatMask[p] != 0u)
                {
                    continue;
                }
                const f64 delta = Luma(cast, i) - Luma(control, i);
                out[p] = delta < -kMaskThreshold ? 1u : 0u;
                brightened += delta > kMaskThreshold ? 1u : 0u;
                darkening += std::max(0.0, -delta);
            }
            return out;
        }

        // The whole A/B for one lamp in one cell: the atlas route, the VSM's
        // layers, and the negative control -- the layers with the groom route
        // switched off, from a restarted VSM so no cached page holds the coat.
        // `cell` is "<Path>[_<Variant>]"; the caller sets the path and whatever
        // else the cell names. Asserts the VSM's shadow is there, and where the
        // atlas puts it.
        void RunLampCase(Lamp lamp, const std::string& cell)
        {
            const char* lampName = lamp == Lamp::Point ? "Point" : "Spot";
            PlaceLamp(lamp);
            SetBodyCasts(false);
            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;

            ASSERT_TRUE(SetVsm(true, false));
            const std::vector<u8> coatMask = DeriveCoatMask();
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            ASSERT_GT(CountMask(coatMask), 12000u) << cell << ": the coat barely registers under the " << lampName;

            const LampShadow atlas = CaptureLampShadow(TestRenderBackend::EvidenceBackendPrefix() + cell + "_Atlas" + lampName);
            ASSERT_TRUE(SetVsm(true, true));
            const LampShadow layers = CaptureLampShadow(TestRenderBackend::EvidenceBackendPrefix() + cell + "_Vsm" + lampName);

            Levers::SetFaultSkipGroomVsmLocalLayers(true);
            ASSERT_TRUE(SetVsm(false, true) && SetVsm(true, true));
            Routing().m_CastShadows = true;
            std::vector<u8> faulted;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + cell + "_Vsm" + lampName + "NoLocalLayers", faulted);
            Levers::SetFaultSkipGroomVsmLocalLayers(false);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());

            f64 atlasDarkening = 0.0;
            f64 layerDarkening = 0.0;
            f64 faultDarkening = 0.0;
            u32 atlasBrighter = 0;
            u32 layerBrighter = 0;
            u32 faultBrighter = 0;
            const std::vector<u8> byAtlas = Darkened(atlas.Cast, atlas.Control, coatMask, atlasDarkening, atlasBrighter);
            const std::vector<u8> byLayers = Darkened(layers.Cast, layers.Control, coatMask, layerDarkening, layerBrighter);
            const std::vector<u8> byFault = Darkened(faulted, layers.Control, coatMask, faultDarkening, faultBrighter);
            u32 both = 0;
            u32 either = 0;
            for (sizet p = 0; p < byAtlas.size(); ++p)
            {
                both += (byAtlas[p] != 0u && byLayers[p] != 0u) ? 1u : 0u;
                either += (byAtlas[p] != 0u || byLayers[p] != 0u) ? 1u : 0u;
            }
            const u32 atlasPixels = CountMask(byAtlas);
            const u32 layerPixels = CountMask(byLayers);
            const u32 faultPixels = CountMask(byFault);
            const f64 overlap = either > 0u ? static_cast<f64>(both) / static_cast<f64>(either) : 0.0;
            const f64 ratio = atlasDarkening > 0.0 ? layerDarkening / atlasDarkening : 0.0;
            std::printf("[groom-scene-shadow] %-22s %-5s atlas %6u px (%.0f), VSM layers %6u px (%.0f; %u layer "
                        "draws), overlap %.3f, darkening ratio %.3f | no local layers %u px (negative control) | "
                        "brighter %u/%u/%u\n",
                        cell.c_str(), lampName, atlasPixels, atlasDarkening, layerPixels, layerDarkening,
                        layers.Stats.VirtualShadowLocalLayerDraws, overlap, ratio, faultPixels, atlasBrighter,
                        layerBrighter, faultBrighter);
            std::fflush(stdout);

            // The technique each frame ran: the atlas drew the coat and no layer
            // did; then the layers drew it and the atlas, which has no entries
            // under LocalLights, did not.
            EXPECT_GT(atlas.Stats.AtlasDraws, 0u) << cell << ": the reference frame did not run the atlas route";
            EXPECT_EQ(atlas.Stats.VirtualShadowLocalLayerDraws, 0u) << cell;
            EXPECT_GT(layers.Stats.VirtualShadowLocalLayerDraws, 0u)
                << cell << ": the " << lampName << " is served by the VSM's layers and no layer drew the coat";
            EXPECT_EQ(layers.Stats.AtlasDraws, 0u) << cell << ": the lamp still went through the atlas";

            // THE SENSITIVITY CHECKS FIRST: the reference sees a shadow, and the
            // gap #1592 closed -- no groom in the layers -- shows none.
            ASSERT_GT(atlasPixels, 2000u) << cell << ": the atlas reference shows no coat shadow to compare against";
            ASSERT_LT(faultPixels, atlasPixels / 50u)
                << cell << ": with no groom drawn into the layers the lamp still cast the coat's shadow, so this "
                           "case cannot tell the fix from the gap";

            EXPECT_GT(layerPixels, atlasPixels / 2u) << cell << ": the VSM's layers cast far less coat shadow than the atlas";
            EXPECT_GT(overlap, 0.6) << cell << ": the VSM's coat shadow is not where the atlas puts it";
            EXPECT_GT(ratio, 0.6) << cell << ": the VSM's coat shadow is much lighter than the atlas's";
            EXPECT_LT(ratio, 1.6) << cell << ": the VSM's coat shadow is much darker than the atlas's";
            EXPECT_LT(layerBrighter, std::max(layerPixels / 100u, 1u)) << cell << ": a caster can only remove light";
        }

        [[nodiscard]] static const GroomShadowCasterStats& CasterStats()
        {
            static const GroomShadowCasterStats kEmpty{};
            const auto* pass = Renderer3D::GetGroomRenderPass();
            return pass != nullptr ? pass->GetStats().SceneShadow : kEmpty;
        }

        /// The coat's screen footprint, derived by toggling the strands off and
        /// taking the pixels that moved. Leaves the routing untouched.
        std::vector<u8> DeriveCoatMask()
        {
            std::vector<u8> withCoat;
            Capture({}, withCoat);
            Groom().m_RenderStrands = false;
            std::vector<u8> without;
            Capture({}, without);
            Groom().m_RenderStrands = true;
            return DeriveMask(withCoat, without);
        }
    };

    // ── 1-3. Both directions, in the same frame, on every rendering path ────

    TEST_F(GroomSceneShadowVisualEvidenceTest, BothDirectionsAreVisibleInTheSameFrameOnEveryRenderingPath)
    {
        struct PathCase
        {
            const char* Name;
            RenderingPath Path;
        };
        const std::array<PathCase, 3> paths = { {
            { "Forward", RenderingPath::Forward },
            { "ForwardPlus", RenderingPath::ForwardPlus },
            { "Deferred", RenderingPath::Deferred },
        } };

        for (const PathCase& pathCase : paths)
        {
            Renderer3D::GetRendererSettings().Path = pathCase.Path;
            Renderer3D::ApplyRendererSettings();

            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;

            const std::vector<u8> coatMask = DeriveCoatMask();
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const u32 coatPixels = CountMask(coatMask);
            ASSERT_GT(coatPixels, 12000u)
                << pathCase.Name
                << ": the coat covers too little of the frame for the masks to mean anything. A difference "
                   "assertion cannot catch an empty frame, so this is the coverage floor that can.";
            ASSERT_LT(coatPixels, kWidth * kHeight * 3u / 4u)
                << pathCase.Name << ": the coat mask swallowed the frame, so the 'scene' region is not the scene";

            // THE CONTROL: routed neither way.
            std::vector<u8> control;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadowOff") + pathCase.Name, control);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            // HAIR -> SCENE alone.
            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = false;
            std::vector<u8> castOnly;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + pathCase.Name + "_CastOnly", castOnly);

            // SCENE -> HAIR alone.
            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> receiveOnly;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + pathCase.Name + "_ReceiveOnly", receiveOnly);

            // BOTH, in ONE frame — acceptance criterion 4, which two separate
            // captures explicitly do not satisfy.
            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> both;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + pathCase.Name, both);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            const f64 sceneControl = MeanLumaIn(control, coatMask, /*inside=*/false);
            const f64 sceneCast = MeanLumaIn(castOnly, coatMask, false);
            const f64 sceneBoth = MeanLumaIn(both, coatMask, false);
            const f64 coatControl = MeanLumaIn(control, coatMask, /*inside=*/true);
            const f64 coatReceive = MeanLumaIn(receiveOnly, coatMask, true);
            const f64 coatBoth = MeanLumaIn(both, coatMask, true);

            const u32 sceneCastPixels = CountDifferingIn(castOnly, control, coatMask, false);
            const u32 sceneBothPixels = CountDifferingIn(both, control, coatMask, false);
            const u32 coatReceivePixels = CountDifferingIn(receiveOnly, control, coatMask, true);
            const u32 coatBothPixels = CountDifferingIn(both, control, coatMask, true);

            std::printf("[groom-scene-shadow] %-11s coat px %6u | scene luma %.3f -> cast %.3f (%u px),"
                        " both %.3f (%u px) | coat luma %.3f -> receive %.3f (%u px), both %.3f (%u px)\n",
                        pathCase.Name, coatPixels, sceneControl, sceneCast, sceneCastPixels, sceneBoth,
                        sceneBothPixels, coatControl, coatReceive, coatReceivePixels, coatBoth, coatBothPixels);

            // 1. HAIR -> SCENE. The coat's own shadow landing on the ground.
            EXPECT_LT(sceneCast, sceneControl - 0.25)
                << pathCase.Name
                << ": turning casting on did not darken the scene around the coat. A caster family that was "
                   "never routed into the frame's directional technique renders exactly like the control, and "
                   "nothing else detects that.";

            // 2. SCENE -> HAIR. The occluder's shadow landing on the coat.
            EXPECT_LT(coatReceive, coatControl - 0.25)
                << pathCase.Name
                << ": turning receiving on did not darken the coat under the occluder, so GroomStrand.glsl is "
                   "declaring the shadow samplers and not reading them";

            // 3. BOTH, IN THE SAME FRAME.
            EXPECT_LT(sceneBoth, sceneControl - 0.25) << pathCase.Name << ": the both-on frame lost the cast half";
            EXPECT_LT(coatBoth, coatControl - 0.25) << pathCase.Name << ": the both-on frame lost the receive half";
            EXPECT_GT(sceneBothPixels, 2000u)
                << pathCase.Name
                << ": too little of the scene changed in the both-on frame for the coat's shadow to be on it";
            EXPECT_GT(coatBothPixels, 2000u)
                << pathCase.Name << ": too little of the coat changed in the both-on frame";

            // AND THE COAT IS STILL LIT. A coat that is both a caster and a
            // receiver is occluded by its own strands in the map, and a shadow
            // map is a BINARY test on something that is not binary -- so
            // without the receiver offset every strand behind the outermost
            // widened ribbon reads as fully shadowed and the coat goes BLACK.
            // Measured at 0.22 mean luma against a 44.98 control before the
            // offset was regated onto CASTING rather than onto the density
            // volume. A black coat is indistinguishable from a correct
            // silhouette, which is why this floor is an assertion and not a
            // look (groom-coat-self-shadowing.md rule 10).
            EXPECT_GT(coatBoth, coatControl * 0.15)
                << pathCase.Name
                << ": the coat went black with both directions on. That is the coat occluding ITSELF through "
                   "the shadow map -- the receiver is supposed to be offset past this groom's own strands "
                   "whenever it casts.";

            // And the counters agree with the pixels. A frame where the pixels
            // moved and the counters read zero is a frame whose difference came
            // from somewhere else.
            const GroomShadowCasterStats& stats = CasterStats();
            EXPECT_EQ(stats.GroomsAskedToCast, 1u) << pathCase.Name;
            EXPECT_EQ(stats.GroomsCasting, 1u) << pathCase.Name;
            EXPECT_EQ(stats.GroomsWithoutGeometry, 0u) << pathCase.Name;
            EXPECT_GT(stats.CascadeDraws, 0u)
                << pathCase.Name
                << ": the coat is a caster and the CSM cascades drew none of it — the technique is not wired";
            EXPECT_FALSE(stats.VirtualShadowMapActive)
                << pathCase.Name << ": this fixture is the CSM cell; the VSM cell is evidenced separately";
        }
    }

    // ── 4. The one-texel floor is what makes a coat cast at all ─────────────

    TEST_F(GroomSceneShadowVisualEvidenceTest, TheOneTexelWidthFloorIsWhatMakesTheCoatCastAtAll)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();

        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = false;
        const std::vector<u8> coatMask = DeriveCoatMask();
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        std::vector<u8> control;
        Capture({}, control);

        Routing().m_CastShadows = true;

        // THE FLOOR OFF. A 70 um strand against a cascade texel of a few
        // centimetres is about a thousandth of a texel wide, so rasterised
        // honestly it crosses a texel centre essentially never.
        Routing().m_ShadowWidthTexels = 0.0f;
        std::vector<u8> honest;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_NoWidthFloor", honest);

        Routing().m_ShadowWidthTexels = 1.0f;
        std::vector<u8> widened;
        Capture({}, widened);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        const f64 sceneControl = MeanLumaIn(control, coatMask, false);
        const f64 sceneHonest = MeanLumaIn(honest, coatMask, false);
        const f64 sceneWidened = MeanLumaIn(widened, coatMask, false);

        const f64 honestDarkening = sceneControl - sceneHonest;
        const f64 widenedDarkening = sceneControl - sceneWidened;
        std::printf("[groom-scene-shadow] width floor 0 -> %.3f darkening, 1 texel -> %.3f darkening\n",
                    honestDarkening, widenedDarkening);

        EXPECT_GT(widenedDarkening, 0.25) << "the widened coat cast nothing measurable";

        // A LOWER BOUND, and the reason is a property of this fixture rather
        // than of the mechanism. These strands are 6 mm across so that the
        // coat is legible in a capture at all -- roughly a cascade texel -- so
        // they already cast something without the floor, and the ratio here
        // comes out near 2. Real hair is 70 um, where the same arithmetic
        // gives 139x and the honest arm casts NOTHING; that figure is a
        // measurement and it lives in
        // GroomShadowWidening.AHairIsFarBelowACascadeTexelSoTheFloorIsWhatMakesItCast,
        // because a fixture whose coat is invisible cannot carry it.
        //
        // What this case is for is that the floor is LIVE and monotone on real
        // pixels, which the CPU test cannot say.
        EXPECT_GT(widenedDarkening, honestDarkening * 1.5)
            << "widening the strands to a shadow texel bought less than half again the occlusion that "
               "rasterising them honestly did, so the floor is not reaching the raster";

        // This is the Forward scene immediately after the three-path case in
        // the shared process (#1666). Recycled image contents in the black
        // IBL cube can wash out the shadows and still satisfy the width ratio
        // above. Measure the two diffuse terms on unobstructed ground.
        Routing().m_CastShadows = false;
        Groom().m_RenderStrands = false;
        auto& tap = Renderer3D::GetPostProcessSettings().LightingDebugTap;
        const auto savedTap = tap;
        const auto captureFloorLuma = [&](LightingTap term, const char* name)
        {
            tap = term;
            std::vector<u8> pixels;
            Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + name, pixels);
            if (HasFatalFailure())
                return 0.0;

            constexpr u32 kFloorX = 180;
            constexpr u32 kFloorY = 550;
            constexpr u32 kFloorWidth = 80;
            constexpr u32 kFloorHeight = 60;
            f64 sum = 0.0;
            for (u32 y = kFloorY; y < kFloorY + kFloorHeight; ++y)
                for (u32 x = kFloorX; x < kFloorX + kFloorWidth; ++x)
                    sum += Luma(pixels, (y * kWidth + x) * 4u);
            return sum / (kFloorWidth * kFloorHeight);
        };
        const f64 direct = captureFloorLuma(LightingTap::DirectDiffuse, "Forward_BlackSkyDirect");
        const f64 indirect = captureFloorLuma(LightingTap::IndirectDiffuse, "Forward_BlackSkyIndirect");
        tap = savedTap;
        ASSERT_FALSE(HasFatalFailure());
        std::printf("[groom-scene-shadow] black sky floor diffuse luma: direct %.3f, indirect %.3f\n",
                    direct, indirect);
        // Direct luma measured about 148. The floor at 30 catches a lost sun.
        // The black sky should contribute zero, within one 8-bit luma step.
        constexpr f64 kMinDirectLuma = 30.0;
        constexpr f64 kMaxIndirectLuma = 1.0;
        EXPECT_GT(direct, kMinDirectLuma) << "the sun no longer lights the unobstructed ground";
        EXPECT_LE(indirect, kMaxIndirectLuma) << "the black environment supplies indirect diffuse light";
    }

    // ── 9. The caster subset (#1533 E1) ──────────────────────────────────
    //
    // Where the floor draws every strand several times its true width, a view
    // casts only the share GroomShadowCasterFraction allows -- a prefix of a
    // hashed strand order. Pinned here on real pixels: the rule actually thins
    // a coat thin enough for the floor to dominate, the lever casts whole, a
    // subset NEVER ADDS SHADOW (its depth map holds a subset of the same
    // occluders, so every texel is at least as far), it still casts, and the
    // measurement is sensitive to the share (the 1/64 negative control).
    TEST_F(GroomSceneShadowVisualEvidenceTest, ACoatCastsTheShareItsTexelsNeedAndASubsetNeverAddsShadow)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();

        struct FractionRestore
        {
            ~FractionRestore()
            {
                Levers::SetGroomShadowCasterFraction(std::nullopt);
            }
        } restore;

        // A FIFTIETH of the fixture's 6 mm: 0.12 mm at the root, far under a
        // cascade texel here, so the floor -- and the subset -- is in play. The
        // body out of the map, so the ground's shadow is the coat's alone.
        Groom().m_WidthScale = 0.02f;
        SetBodyCasts(false);
        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = false;
        const std::vector<u8> coatMask = DeriveCoatMask();
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        std::vector<u8> control;
        Capture({}, control);

        Routing().m_CastShadows = true;
        const auto shadowStats = []
        {
            const GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
            return pass != nullptr ? pass->GetStats().SceneShadow : GroomShadowCasterStats{};
        };

        Levers::SetGroomShadowCasterFraction(1.0f);
        std::vector<u8> whole;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_CasterWhole", whole);
        const GroomShadowCasterStats wholeStats = shadowStats();

        Levers::SetGroomShadowCasterFraction(std::nullopt);
        std::vector<u8> subset;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_CasterSubset", subset);
        const GroomShadowCasterStats subsetStats = shadowStats();

        Levers::SetGroomShadowCasterFraction(1.0f / 64.0f);
        std::vector<u8> sliver;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_CasterSixtyFourth", sliver);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        std::printf("[groom-scene-shadow] caster segments: whole %llu of %llu, rule %llu of %llu\n",
                    static_cast<unsigned long long>(wholeStats.SegmentsCast),
                    static_cast<unsigned long long>(wholeStats.SegmentsWhole),
                    static_cast<unsigned long long>(subsetStats.SegmentsCast),
                    static_cast<unsigned long long>(subsetStats.SegmentsWhole));
        ASSERT_GT(wholeStats.SegmentsWhole, 0u) << "the coat cast nothing, so nothing below means anything";
        EXPECT_EQ(wholeStats.SegmentsCast, wholeStats.SegmentsWhole) << "the lever at 1 must cast every strand";
        EXPECT_EQ(subsetStats.SegmentsWhole, wholeStats.SegmentsWhole);
        EXPECT_LT(subsetStats.SegmentsCast, subsetStats.SegmentsWhole / 2u)
            << "a coat a tenth of a texel thick was cast at more than half its strands: the rule is not thinning";
        EXPECT_GT(subsetStats.SegmentsCast, 0u);

        // Per pixel, on the scene (off the coat): the subset is never darker
        // than the whole cast beyond the frame's own noise.
        u32 darker = 0;
        u32 scenePixels = 0;
        f64 wholeDarkening = 0.0;
        f64 subsetDarkening = 0.0;
        f64 sliverDarkening = 0.0;
        for (sizet i = 0, p = 0; i + 3 < control.size() && p < coatMask.size(); i += 4, ++p)
        {
            if (coatMask[p] != 0u)
            {
                continue;
            }
            ++scenePixels;
            darker += Luma(subset, i) < Luma(whole, i) - 2.0 ? 1u : 0u;
            wholeDarkening += std::max(0.0, Luma(control, i) - Luma(whole, i));
            subsetDarkening += std::max(0.0, Luma(control, i) - Luma(subset, i));
            sliverDarkening += std::max(0.0, Luma(control, i) - Luma(sliver, i));
        }
        std::printf("[groom-scene-shadow] ground darkening (luma sum): whole %.0f, rule %.0f, 1/64 %.0f; "
                    "%u of %u scene pixels darker under the subset\n",
                    wholeDarkening, subsetDarkening, sliverDarkening, darker, scenePixels);

        EXPECT_LE(darker, scenePixels / 1000u) << "a subset of the occluders added shadow somewhere";
        EXPECT_GT(wholeDarkening, 0.0);
        // The strand-layer floor (kGroomCasterMinLayers): without it this coat
        // -- 6000 strands, far apart against these cascades -- cast a sixteenth
        // of its strands and the ground showed them one by one, in streaks and
        // blocks where the whole cast is a solid disk (measured: half the
        // darkening). With it the subset still lays four layers over every texel.
        EXPECT_GT(subsetDarkening, 0.9 * wholeDarkening)
            << "the subset left gaps between its strands that the whole cast filled";
        EXPECT_LT(sliverDarkening, 0.75 * subsetDarkening)
            << "a sixty-fourth of the coat shadowed as much as the rule's share, so this measurement cannot see "
               "the share at all";
    }

    // ── 6. MSAA ────────────────────────────────────────────────────────────

    TEST_F(GroomSceneShadowVisualEvidenceTest, BothDirectionsSurviveMsaa)
    {
        // MSAA IS A CELL for the reason it is one in #1248's fixture: hair is
        // sub-pixel geometry, and the light-space width floor this feature
        // rests on is a coverage argument. If anything here were evaluated per
        // SAMPLE rather than per fragment, the sample count would move it.
        //
        // MSAASampleCount lives on DeferredSettings, not RendererSettings — it
        // is a G-Buffer setting on the deferred path only. That is measured
        // here rather than assumed, and it is also why a live sweep of the MCP
        // 'msaa' token on the FORWARD path reports the frame unchanged: the
        // setting is genuinely inert there.
        //
        // EACH SAMPLE COUNT IS ITS OWN A/B, never the two frames against each
        // other: comparing the two MSAA frames would pass with the routing
        // never sampled at all, which is the "an assertion that passes on a
        // frame with nothing in it" failure.
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        auto& deferred = Renderer3D::GetRendererSettings().Deferred;
        const u32 restoreSamples = deferred.MSAASampleCount;

        struct Variant
        {
            const char* Name;
            u32 Samples;
        };
        const std::array<Variant, 2> variants = { { { "NoMsaa", 1u }, { "Msaa4", 4u } } };

        f64 sceneEffect[2] = { 0.0, 0.0 };
        f64 coatEffect[2] = { 0.0, 0.0 };

        for (sizet v = 0; v < variants.size(); ++v)
        {
            deferred.MSAASampleCount = variants[v].Samples;
            Renderer3D::ApplyRendererSettings();

            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;
            const std::vector<u8> coatMask = DeriveCoatMask();
            if (::testing::Test::HasFatalFailure())
            {
                deferred.MSAASampleCount = restoreSamples;
                Renderer3D::ApplyRendererSettings();
                return;
            }

            std::vector<u8> control;
            Capture((TestRenderBackend::EvidenceName("GroomSceneShadowOff") + "Deferred_") + variants[v].Name, control);

            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> routed;
            Capture((TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_") + variants[v].Name, routed);
            if (::testing::Test::HasFatalFailure())
            {
                deferred.MSAASampleCount = restoreSamples;
                Renderer3D::ApplyRendererSettings();
                return;
            }

            sceneEffect[v] = MeanLumaIn(control, coatMask, false) - MeanLumaIn(routed, coatMask, false);
            coatEffect[v] = MeanLumaIn(control, coatMask, true) - MeanLumaIn(routed, coatMask, true);
            std::printf("[groom-scene-shadow] MSAA %u: scene darkening %.3f, coat darkening %.3f\n",
                        variants[v].Samples, sceneEffect[v], coatEffect[v]);

            EXPECT_GT(sceneEffect[v], 0.25)
                << variants[v].Name << ": the coat cast nothing measurable at this sample count";
            EXPECT_GT(coatEffect[v], 0.25)
                << variants[v].Name << ": the coat received nothing measurable at this sample count";
        }

        deferred.MSAASampleCount = restoreSamples;
        Renderer3D::ApplyRendererSettings();

        // And of the SAME ORDER at both counts. MSAA legitimately moves edge
        // pixels — a coat is almost all edge — but it must not halve or double
        // what the routing does, which is what a per-sample evaluation would
        // look like.
        const f64 sceneRatio = sceneEffect[1] / sceneEffect[0];
        const f64 coatRatio = coatEffect[1] / coatEffect[0];
        std::printf("[groom-scene-shadow] MSAA 4x/1x effect ratio: scene %.3f, coat %.3f\n", sceneRatio,
                    coatRatio);
        EXPECT_GT(sceneRatio, 0.5);
        EXPECT_LT(sceneRatio, 2.0);
        EXPECT_GT(coatRatio, 0.5);
        EXPECT_LT(coatRatio, 2.0);
    }

    // ── 5. A caster is not shadowed by its own cast ────────────────────────

    TEST_F(GroomSceneShadowVisualEvidenceTest, ACoatThatCastsIsNotShadowedByItsOwnStrands)
    {
        // THE REGRESSION THIS EXISTS FOR, as a number. With the receiver offset
        // gated on the density VOLUME rather than on CASTING, a coat with both
        // directions routed and no volume fell from 44.98 mean luma to 0.22 —
        // black. A shadow map is a BINARY visibility test and a coat is not
        // binary, so once this groom's own widened ribbons are in the map every
        // strand behind the outermost layer reads as fully shadowed.
        //
        // An ABSOLUTE assertion rather than a ratio, and that is the lesson of
        // the version this replaces: it compared the volume-on and volume-off
        // arms on the assumption that only one of them was offset, and once the
        // gate moved to casting both read 0.000 and the ratio became 0/0. What
        // is actually being claimed is that a coat nothing else shadows stays
        // LIT, and that is a claim about one number.
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();

        // NOTHING ELSE MAY SHADOW THE COAT, or the measurement cannot tell the
        // coat's own cast from the occluder's -- and since #1533 that includes
        // the body, which now shadows the fur on its far side from the sun.
        GetScene().DestroyEntity(m_OccluderEntity);
        m_OccluderEntity = {};
        SetBodyCasts(false);

        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = false;
        const std::vector<u8> coatMask = DeriveCoatMask();
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        const auto measure = [&](bool volumeActive, const std::string& saveAs)
        {
            Coat().m_Enabled = volumeActive;

            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;
            std::vector<u8> control;
            Capture({}, control);

            Routing().m_CastShadows = true;
            Routing().m_ReceiveShadows = true;
            std::vector<u8> routed;
            Capture(saveAs, routed);

            const f64 controlLuma = MeanLumaIn(control, coatMask, true);
            const f64 routedLuma = MeanLumaIn(routed, coatMask, true);
            std::printf("[groom-scene-shadow] %-9s volume: coat luma %.3f -> %.3f with both directions routed\n",
                        volumeActive ? "with" : "without", controlLuma, routedLuma);
            return std::pair<f64, f64>{ controlLuma, routedLuma };
        };

        // BOTH VOLUME STATES, because the offset is gated on CASTING and
        // therefore must hold in both — and the one that broke was the arm
        // WITHOUT a volume, which is the commonest authoring.
        const auto [noVolControl, noVolRouted] = measure(false, TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_NoCoatVolume");
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        const auto [volControl, volRouted] = measure(true, TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_CoatVolume");
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        ASSERT_GT(noVolControl, 10.0) << "the control coat is already almost black, so this case cannot measure "
                                         "whether routing darkened it";

        EXPECT_GT(noVolRouted, noVolControl * 0.8)
            << "with NO density volume and nothing else shadowing it, routing both directions darkened the coat "
               "by more than a fifth. That is the coat occluding ITSELF through the shadow map: the receiver is "
               "supposed to be offset past this groom's own strands whenever it casts, and gating that offset on "
               "the volume instead is what took this coat to 0.22 luma against a 44.98 control.";

        EXPECT_GT(volRouted, volControl * 0.8)
            << "with the density volume active, routing both directions darkened the coat by more than a fifth "
               "on top of what the volume already charges it — which is the double count the light-exit receiver "
               "offset exists to remove";
    }

    // ── 7. The Virtual Shadow Map cell, and a moving coat's cached pages ────
    //
    // #1380 routed grooms into the VSM's clip levels and never invalidated the
    // pages they had been drawn into (#1523). The VSM caches a page until
    // something marks it dirty, so a coat that MOVES leaves its old silhouette
    // in every cached page it crossed -- a shadow that stays behind, which
    // reads as a lighting bug two subsystems away. The comparison that detects
    // it is against a FROM-SCRATCH render of the same state: the VSM is
    // restarted (which drops every cached page) and the moved coat captured
    // again. A frame that matches the fresh one has no stale silhouette in it.
    TEST_F(GroomSceneShadowVisualEvidenceTest, TheVirtualShadowMapCastsAndFollowsAMovingCoat)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        // Process-wide shadow settings: restored on EVERY exit, the way the VSM
        // evidence test restores them, or a failure here leaves VSM on for every
        // later test in the process.
        const auto setVsm = [](bool enabled)
        {
            auto& shadowMap = Renderer3D::GetShadowMap();
            ShadowSettings settings = shadowMap.GetSettings();
            settings.VSM.Enabled = enabled;
            shadowMap.SetSettings(settings);
            return shadowMap.IsVirtualShadowMapActive() == enabled;
        };
        struct VsmRestore
        {
            std::function<bool(bool)> Set;
            ~VsmRestore()
            {
                (void)Set(false);
            }
        } restore{ setVsm };
        if (!setVsm(true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }

        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = false;
        const std::vector<u8> coatMask = DeriveCoatMask();
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        std::vector<u8> control;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadowOff") + "Deferred_Vsm", control);

        Routing().m_CastShadows = true;
        std::vector<u8> cast;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_Vsm", cast);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        const GroomShadowCasterStats castStats = CasterStats();
        const f64 sceneControl = MeanLumaIn(control, coatMask, /*inside=*/false);
        const f64 sceneCast = MeanLumaIn(cast, coatMask, false);
        const u32 castPixels = CountDifferingIn(cast, control, coatMask, false);
        std::printf("[groom-scene-shadow] VSM         scene luma %.3f -> cast %.3f (%u px) | level draws %u, "
                    "cascade draws %u\n",
                    sceneControl, sceneCast, castPixels, castStats.VirtualShadowLevelDraws, castStats.CascadeDraws);

        EXPECT_TRUE(castStats.VirtualShadowMapActive) << "this is the VSM cell; the frame ran the CSM cascades";
        EXPECT_GT(castStats.VirtualShadowLevelDraws, 0u)
            << "the coat is a caster and no VSM clip level drew it -- the family is not wired into the VSM";
        EXPECT_LT(sceneCast, sceneControl - 0.25) << "casting through the VSM did not darken the scene";
        EXPECT_GT(castPixels, 2000u) << "too little of the scene changed for the coat's VSM shadow to be on it";

        // Move the coat sideways. The body stays: it is a separate caster, and
        // its shadow is the same in every frame compared below.
        auto& groomTransform = m_GroomEntity.GetComponent<TransformComponent>();
        const glm::vec3 home = groomTransform.Translation;
        const glm::vec3 away = home + glm::vec3(-1.3f, 0.0f, 0.4f);
        const auto restartVsm = [&setVsm]()
        {
            // Restarting the VSM drops every cached page, so the next frame is a
            // from-scratch render with nothing in it that could be stale.
            return setVsm(false) && setVsm(true);
        };

        // THE NEGATIVE CONTROL FIRST: the same move with the groom invalidation
        // switched off. It must leave the old silhouette behind, or the
        // stale-page check below could not see staleness at all -- a VSM that
        // happened to redraw every page every frame would pass it for free.
        struct FaultRestore
        {
            ~FaultRestore()
            {
                Levers::SetFaultSkipGroomVsmInvalidation(false);
            }
        } faultRestore;
        Levers::SetFaultSkipGroomVsmInvalidation(true);
        groomTransform.Translation = away;
        std::vector<u8> movedWithoutInvalidation;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmMovedNoInvalidation", movedWithoutInvalidation);
        Levers::SetFaultSkipGroomVsmInvalidation(false);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        // The reference: the coat at `away`, rendered from scratch.
        ASSERT_TRUE(restartVsm());
        std::vector<u8> fresh;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmMovedFresh", fresh);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        // The real move: warm the cache at home from scratch, then move once and
        // read the counter on THAT frame -- the frame the move happens in is the
        // only one that has anything to invalidate for an unbound coat.
        groomTransform.Translation = home;
        ASSERT_TRUE(restartVsm());
        Step(3);
        groomTransform.Translation = away;
        Step(1);
        const u32 invalidations = CasterStats().VirtualShadowInvalidations;
        std::vector<u8> moved;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmMoved", moved);
        groomTransform.Translation = home;
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        const std::vector<u8> none(coatMask.size(), 0u);
        const u32 stalePixels = CountDifferingIn(moved, fresh, none, /*inside=*/false);
        const u32 staleWithoutInvalidation = CountDifferingIn(movedWithoutInvalidation, fresh, none, false);
        const u32 shadowMovedPixels = CountDifferingIn(cast, fresh, none, false);
        std::printf("[groom-scene-shadow] VSM moved   invalidations %u | moved vs fresh %u px, without invalidation "
                    "%u px (negative control) | home vs fresh %u px (the shadow moved)\n",
                    invalidations, stalePixels, staleWithoutInvalidation, shadowMovedPixels);

        // THE SENSITIVITY CHECKS FIRST: the comparison can see a moved shadow at
        // all, and it can see a stale one.
        ASSERT_GT(shadowMovedPixels, 2000u)
            << "moving the coat did not move anything the comparison can see, so the stale-page check below "
               "would pass on a frame with no groom shadow in it";
        ASSERT_GT(staleWithoutInvalidation, 2000u)
            << "with the groom invalidation switched off the moved frame still matched a from-scratch render, "
               "so this check cannot see a stale page and its pass below would mean nothing";
        EXPECT_GT(invalidations, 0u) << "the coat moved with the VSM on and no page was invalidated for it";
        EXPECT_LT(stalePixels, 250u)
            << "the moved coat's frame differs from a from-scratch render of the same state by " << stalePixels
            << " pixels: its old silhouette is still in the VSM's cached pages";
    }

    // ── 8. The body shadows its own fur, and the fur still not itself ────────
    //
    // #1323 moved every strand's lookup to where the light LEAVES the coat's
    // box, so its own strands in the map could not shadow it twice. That point
    // is outside the body, so the map answered only for occluders beyond the
    // coat: the body the fur grows on shadowed none of it, and a coat lit from
    // behind was lit THROUGH the animal. Since #1533 the strands sample the
    // OPAQUE cascades -- copied before any groom cast -- at themselves.
    //
    // Three frames settle it, all with both directions routed and the sun
    // behind the coat, so the fur the camera sees is on the body's far side:
    //
    //   * the old receiver, re-created by a fault lever: the coat must stay
    //     LIT, or this case could not see the defect at all;
    //   * the fix: the body darkens the coat it shadows;
    //   * the fix with the body not casting: nothing else shadows the coat, so
    //     it must be as lit as with no routing -- its own strands are not in
    //     the copy, which is the double count the exit point existed to stop.
    TEST_F(GroomSceneShadowVisualEvidenceTest, TheBodyShadowsItsOwnFurAndTheFurStillNotItself)
    {
        // BEHIND AND ABOVE, towards the camera: the camera faces the body's
        // shadowed side, and the coat's own cast falls in front of the body.
        RunBacklitBodyCase("sun", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_Backlit", ShadowMap::OpaqueCopy::Cascades,
                           [this]
                           {
                               m_LightEntity.GetComponent<DirectionalLightComponent>().m_Direction =
                                   glm::normalize(glm::vec3(0.25f, -0.55f, 0.80f));
                           });
    }

    // The same under a SPOT light, whose shadow is a tile of the local-light
    // atlas: the atlas is split and copied as the cascades are, and a strand
    // samples the opaque atlas at itself. The sun goes, so the spot is the only
    // light and every darkened pixel is its shadow.
    TEST_F(GroomSceneShadowVisualEvidenceTest, TheBodyShadowsItsOwnFurUnderASpotLight)
    {
        RunBacklitBodyCase("spot", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_SpotBacklit", ShadowMap::OpaqueCopy::Atlas,
                           [this]
                           {
                               GetScene().DestroyEntity(m_LightEntity);
                               m_LightEntity = GetScene().CreateEntity("Spot");
                               const glm::vec3 travels = glm::normalize(glm::vec3(0.25f, -0.55f, 0.80f));
                               // Six metres back along the sun's direction, its
                               // cone just wider than the coat seen from there.
                               m_LightEntity.GetComponent<TransformComponent>().Translation =
                                   glm::vec3(0.0f, 1.45f, 0.0f) - (travels * 6.0f);
                               auto& spot = m_LightEntity.AddComponent<SpotLightComponent>();
                               spot.m_Direction = travels;
                               spot.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                               spot.m_Intensity = 60.0f;
                               spot.m_Range = 15.0f;
                               spot.m_InnerCutoff = 20.0f;
                               spot.m_OuterCutoff = 26.0f;
                               spot.m_CastShadows = true;
                           });
    }

    // ── #1533: one coat's fur shadows another coat, sun and spot ───────────

    TEST_F(GroomSceneShadowVisualEvidenceTest, OneCoatsFurShadowsAnotherCoatUnderTheSun)
    {
        const glm::vec3 travels = glm::normalize(glm::vec3(-0.45f, -0.78f, -0.44f));
        RunCoatOverCoatCase("sun", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_CoatOverCoat", travels, ShadowMap::OpaqueCopy::Cascades,
                            [this, travels]
                            { m_LightEntity.GetComponent<DirectionalLightComponent>().m_Direction = travels; });
    }

    TEST_F(GroomSceneShadowVisualEvidenceTest, OneCoatsFurShadowsAnotherCoatUnderASpotLight)
    {
        const glm::vec3 travels = glm::normalize(glm::vec3(-0.45f, -0.78f, -0.44f));
        RunCoatOverCoatCase("spot", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_SpotCoatOverCoat", travels, ShadowMap::OpaqueCopy::Atlas,
                            [this, travels]
                            {
                                GetScene().DestroyEntity(m_LightEntity);
                                m_LightEntity = GetScene().CreateEntity("Spot");
                                m_LightEntity.GetComponent<TransformComponent>().Translation =
                                    glm::vec3(0.0f, 1.45f, 0.0f) - (travels * 7.0f);
                                auto& spot = m_LightEntity.AddComponent<SpotLightComponent>();
                                spot.m_Direction = travels;
                                spot.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                                spot.m_Intensity = 60.0f;
                                spot.m_Range = 16.0f;
                                spot.m_InnerCutoff = 20.0f;
                                spot.m_OuterCutoff = 26.0f;
                                spot.m_CastShadows = true;
                            });
    }

    // ── #1533: under the VSM a casting coat sees an occluder just past it ──

    TEST_F(GroomSceneShadowVisualEvidenceTest, UnderTheVsmAnOccluderJustPastTheCoatShadowsItAsUnderTheCascades)
    {
        // The old reach through the light's own normal bias: 7 cm.
        RunVsmNearOccluderCase(
            "sun", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_VsmNearOccluder",
            [this]
            {
                m_LightEntity.GetComponent<DirectionalLightComponent>().m_Direction =
                    glm::normalize(glm::vec3(0.05f, -1.0f, 0.02f));
            },
            [this](bool old)
            { m_LightEntity.GetComponent<DirectionalLightComponent>().m_ShadowNormalBias = old ? 0.07f : 0.01f; });
    }

    TEST_F(GroomSceneShadowVisualEvidenceTest, UnderTheVsmAnOccluderJustPastTheCoatShadowsItUnderASpotLight)
    {
        // The old reach through the atlas's depth bias: a hundred texels of a
        // lamp 1.5 m away is about 7 cm. Process-wide, so put back on every exit.
        const f32 shipped = Renderer3D::GetShadowMap().GetSettings().AtlasDepthBiasTexels;
        RunVsmNearOccluderCase("spot", TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_SpotVsmNearOccluder", [this]
                               { PlaceShortFurSpot({ 0.0f, 1.0f, 0.0f }); }, [shipped](bool old)
                               {
                                   auto& shadowMap = Renderer3D::GetShadowMap();
                                   ShadowSettings settings = shadowMap.GetSettings();
                                   settings.AtlasDepthBiasTexels = old ? 100.0f : shipped;
                                   shadowMap.SetSettings(settings); });
    }

    // The opaque copies' layers, as the shadow map writes them and as the strand
    // shader reads them: two constants on two sides of the language boundary.
    TEST(ShadowMapOpaqueLayers, TheStrandShaderReadsTheLayersTheShadowMapWrites)
    {
        // From the editor root, not the working directory: a GPU gate earlier in the process moves
        // that to OloEditor/, and this test passed only behind one.
        std::ifstream file(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders/GroomStrand.glsl");
        ASSERT_TRUE(file.good()) << OLO_TEST_EDITOR_ROOT << "/assets/shaders/GroomStrand.glsl not found";
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const auto literalAfter = [&text](const std::string& declaration) -> std::string
        {
            const sizet at = text.find(declaration);
            if (at == std::string::npos)
                return {};
            const sizet begin = at + declaration.size();
            const sizet end = text.find(';', begin);
            return end == std::string::npos ? std::string{} : text.substr(begin, end - begin);
        };
        EXPECT_EQ(literalAfter("const int OLO_GROOM_OPAQUE_CSM_LAYER_BASE = "),
                  std::to_string(ShadowMap::OPAQUE_CSM_LAYER_BASE));
        EXPECT_EQ(literalAfter("const float OLO_GROOM_OPAQUE_ATLAS_LAYER = "),
                  std::to_string(ShadowMap::OPAQUE_ATLAS_LAYER) + ".0");
    }

    // ── #1533 follow-up: a strand's atlas offset is texels of its entry ──────
    //
    // A thin occluder just above SHORT fur, under a close spot, and nothing else
    // in the light. The strand moves toward the light by a texel and a half of
    // its atlas entry -- about a millimetre or two here -- so fur 5 mm under a
    // 1 mm strip takes the strip's shadow. The fixed centimetre it replaced put
    // every lookup under the strip ABOVE the strip, and the strip shadowed none
    // of the fur (ShadowMapTest's offset cases state the same geometry).
    //
    // The same frames hold the acne check: the slab the fur grows on, casting or
    // not, must leave the lit fur alone -- under the spot overhead and at a
    // grazing angle. Every pair is captured from ONE pose of this case's own: a
    // camera just above the fur tips and below the strip, looking along it, so
    // the band of fur under the strip is a stripe nothing hides.
    TEST_F(GroomSceneShadowVisualEvidenceTest, AThinOccluderJustAboveShortFurShadowsItUnderACloseSpot)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        constexpr f32 kGap = 0.005f; // from the fur tips to the strip's underside
        // The strip: 1 mm thick, 2 cm wide, running along the view.
        Entity strip;
        BuildShortFurUnderAStrip(kGap, 0.02f, strip);
        ASSERT_FALSE(HasFatalFailure());
        // Receive at the strand against a map with no fur of its own in it.
        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = true;

        const auto capture = [this](const std::string& saveAs, std::vector<u8>& out)
        { CaptureAlongTheStrip(saveAs, out); };

        PlaceShortFurSpot({ 0.0f, 1.0f, 0.0f });
        std::vector<u8> coatMask;
        const u32 coatPixels = ShortFurMask(coatMask);
        ASSERT_FALSE(HasFatalFailure());

        // THE STRIP, casting or not.
        u32 darkened = 0;
        u32 brightened = 0;
        (void)StripShadow(strip, coatMask, TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_ThinOccluder", darkened, brightened);
        ASSERT_FALSE(HasFatalFailure());

        // THE ACNE CHECK, overhead and grazing: the slab casting or not.
        const auto slabMoves = [&](const char* name)
        {
            SetBodyCasts(false);
            std::vector<u8> off;
            capture({}, off);
            SetBodyCasts(true);
            std::vector<u8> on;
            capture({}, on);
            const u32 moved = CountDifferingIn(on, off, coatMask, /*inside=*/true);
            std::printf("[groom-scene-shadow] thin occluder, %s: the slab moved %u of %u fur px\n", name, moved,
                        coatPixels);
            return moved;
        };
        const u32 overhead = slabMoves("spot overhead");
        PlaceShortFurSpot(glm::vec3(0.0f, std::cos(glm::radians(75.0f)), std::sin(glm::radians(75.0f))));
        const u32 grazing = slabMoves("spot at 75 degrees");
        std::printf("[groom-scene-shadow] thin occluder: %u fur px, the strip darkened %u (%u brighter)\n", coatPixels,
                    darkened, brightened);
        std::fflush(stdout);

        EXPECT_GT(darkened, coatPixels / 40u)
            << "a strip 5 mm above the fur shadowed almost none of it: the strand looked the map up above the strip";
        EXPECT_LT(brightened, coatPixels / 200u) << "an occluder can only remove light";
        EXPECT_LT(overhead, coatPixels / 100u) << "the slab the fur grows on shadowed its own lit fur: acne";
        EXPECT_LT(grazing, coatPixels / 100u) << "at a grazing light the slab shadowed its own lit fur: acne";
    }

    // ── #1592: lamps the VSM serves from its local-light layers ─────────────
    //
    // A point light (six cube-face layers) and a spot (one), each on every
    // rendering path, against the atlas route of the same lamp; the negative
    // control in each cell is the layers without the groom route.

    TEST_F(GroomSceneShadowVisualEvidenceTest, APointLampTheVsmServesCastsTheCoatsShadowWhereTheAtlasDoes)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        for (const auto& [name, path] : { std::pair{ "Forward", RenderingPath::Forward },
                                          std::pair{ "ForwardPlus", RenderingPath::ForwardPlus },
                                          std::pair{ "Deferred", RenderingPath::Deferred } })
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            RunLampCase(Lamp::Point, name);
            if (HasFatalFailure())
            {
                return;
            }
        }
    }

    TEST_F(GroomSceneShadowVisualEvidenceTest, ASpotLampTheVsmServesCastsTheCoatsShadowWhereTheAtlasDoes)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        for (const auto& [name, path] : { std::pair{ "Forward", RenderingPath::Forward },
                                          std::pair{ "ForwardPlus", RenderingPath::ForwardPlus },
                                          std::pair{ "Deferred", RenderingPath::Deferred } })
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            RunLampCase(Lamp::Spot, name);
            if (HasFatalFailure())
            {
                return;
            }
        }
    }

    // The same A/B from a second angle, high above and in front: the layers'
    // shadow is placed in 3D, not only where one camera happens to see it.
    TEST_F(GroomSceneShadowVisualEvidenceTest, ALampsCoatShadowThroughTheVsmMatchesTheAtlasFromAbove)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        m_Eye = glm::vec3(0.8f, 7.0f, 5.0f);
        m_Pitch = 0.95f;
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        RunLampCase(Lamp::Point, "Deferred_Above");
        if (HasFatalFailure())
        {
            return;
        }
        RunLampCase(Lamp::Spot, "Deferred_Above");
    }

    // The receiver side is unchanged by #1592, and two cells say so: MSAA 4x
    // (shadow depth is rendered apart from the main target's samples) and a
    // reduced render scale (the VSM marks its pages from the scene depth, so a
    // smaller depth buffer selects coarser mips).
    TEST_F(GroomSceneShadowVisualEvidenceTest, ALampsCoatShadowThroughTheVsmSurvivesMsaaAndARenderScale)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        auto& deferred = Renderer3D::GetRendererSettings().Deferred;
        const u32 restoreSamples = deferred.MSAASampleCount;
        const f32 restoreScale = Renderer3D::GetRenderScale();
        struct Restore
        {
            u32 Samples;
            f32 Scale;
            ~Restore()
            {
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = Samples;
                Renderer3D::SetRenderScale(Scale);
                Renderer3D::ApplyRendererSettings();
            }
        } restoreRenderer{ restoreSamples, restoreScale };

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        deferred.MSAASampleCount = 4u;
        Renderer3D::ApplyRendererSettings();
        RunLampCase(Lamp::Point, "Deferred_Msaa4");
        if (HasFatalFailure())
        {
            return;
        }

        deferred.MSAASampleCount = restoreSamples;
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        Renderer3D::SetRenderScale(0.67f);
        // Twice as thick: at two thirds of the pixels most of this coat's
        // tapering 6 mm strands cover under half a pixel, and the OpaqueRibbon
        // tier the fixture draws in discards a fragment below its 0.5 cutoff, so
        // the coat itself left the frame and its mask came out empty. The A/B
        // compares two techniques casting the same coat, so its width is free.
        Groom().m_WidthScale = 2.0f;
        RunLampCase(Lamp::Point, "Forward_Scale67");
    }

    // A moving coat under a lamp the VSM serves: the layers' cached pages hold
    // the coat's old silhouette until something invalidates them. The
    // invalidation is the clip levels' (AddDynamicInvalidation sweeps every
    // local layer too), so this pins it for the layers: the moved frame matches
    // a from-scratch render, and with the groom invalidation off it does not.
    TEST_F(GroomSceneShadowVisualEvidenceTest, ALampTheVsmServesFollowsAMovingCoat)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        PlaceLamp(Lamp::Point);
        SetBodyCasts(false);
        Routing().m_ReceiveShadows = false;
        Routing().m_CastShadows = true;
        const auto restartVsm = []
        { return SetVsm(false, true) && SetVsm(true, true); };

        std::vector<u8> home;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmPointHome", home);
        const u32 layerDraws = CasterStats().VirtualShadowLocalLayerDraws;

        auto& groomTransform = m_GroomEntity.GetComponent<TransformComponent>();
        const glm::vec3 homePosition = groomTransform.Translation;
        const glm::vec3 away = homePosition + glm::vec3(1.3f, 0.0f, 0.6f);

        // THE NEGATIVE CONTROL FIRST: the move with the groom invalidation off
        // must leave the old silhouette in the layers' cached pages.
        Levers::SetFaultSkipGroomVsmInvalidation(true);
        groomTransform.Translation = away;
        std::vector<u8> movedWithoutInvalidation;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmPointMovedNoInvalidation", movedWithoutInvalidation);
        Levers::SetFaultSkipGroomVsmInvalidation(false);

        // The reference: the coat at `away`, rendered from scratch.
        ASSERT_TRUE(restartVsm());
        std::vector<u8> fresh;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmPointMovedFresh", fresh);

        // The real move: warm the layers at home from scratch, move once.
        groomTransform.Translation = homePosition;
        ASSERT_TRUE(restartVsm());
        Step(3);
        groomTransform.Translation = away;
        Step(1);
        const u32 invalidations = CasterStats().VirtualShadowInvalidations;
        std::vector<u8> moved;
        Capture(TestRenderBackend::EvidenceName("GroomSceneShadow") + "Deferred_VsmPointMoved", moved);
        groomTransform.Translation = homePosition;
        ASSERT_FALSE(HasFatalFailure());

        const std::vector<u8> none(static_cast<sizet>(kWidth) * kHeight, 0u);
        const u32 stalePixels = CountDifferingIn(moved, fresh, none, /*inside=*/false);
        const u32 staleWithoutInvalidation = CountDifferingIn(movedWithoutInvalidation, fresh, none, false);
        const u32 shadowMovedPixels = CountDifferingIn(home, fresh, none, false);
        std::printf("[groom-scene-shadow] VSM point moved: %u layer draws, invalidations %u | moved vs fresh %u px, "
                    "without invalidation %u px (negative control) | home vs fresh %u px\n",
                    layerDraws, invalidations, stalePixels, staleWithoutInvalidation, shadowMovedPixels);
        std::fflush(stdout);

        EXPECT_GT(layerDraws, 0u) << "the point lamp's layers drew no coat, so nothing below is about the layers";
        ASSERT_GT(shadowMovedPixels, 2000u) << "moving the coat moved nothing the comparison can see";
        ASSERT_GT(staleWithoutInvalidation, 2000u)
            << "with the groom invalidation off the moved frame still matched a from-scratch render, so this check "
               "cannot see a stale layer page";
        EXPECT_GT(invalidations, 0u) << "the coat moved and no page was invalidated for it";
        EXPECT_LT(stalePixels, 250u) << "the moved coat's frame differs from a from-scratch render by " << stalePixels
                                     << " pixels: its old silhouette is still in the lamp's cached layer pages";
    }

    // A lamp INSIDE the coat's box (#1592). Under the VSM a strand reads the
    // layers at its coat's light-exit point, where the light leaves the box; with
    // the lamp inside the box that point lies past the lamp, and the layers now
    // hold the coat. Nothing else shadows the coat here, so casting must leave it
    // as lit as receiving alone -- under the atlas (the reference) and the layers.
    TEST_F(GroomSceneShadowVisualEvidenceTest, ALampInsideTheCoatsBoxDoesNotShadowTheCoatWithItsOwnFur)
    {
        const ShadowSettingsRestore restore;
        if (!SetVsm(true, true))
        {
            GTEST_SKIP() << "the Virtual Shadow Map could not start on this device (VirtualShadowMap::Init refused)";
        }
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        PlaceLamp(Lamp::Point);
        // 1.2 m above the coat's centre and a little toward the camera, 0.2 m off
        // the crown's skin. The strands droop (0.825 m by their tips), so the box
        // tops out about 1.37 m above the centre; asserted below from the asset,
        // not taken on trust -- a lamp outside the box tests nothing new.
        const glm::vec3 lampOffset(0.0f, 1.2f, 0.6f);
        m_LightEntity.GetComponent<TransformComponent>().Translation = kCoatCentre + lampOffset;
        m_LightEntity.GetComponent<PointLightComponent>().m_Intensity = 30.0f;
        {
            const Ref<GroomAsset> groom = AssetManager::GetAsset<GroomAsset>(m_GroomHandle);
            ASSERT_TRUE(groom);
            // The coat entity is unscaled and unrotated at kCoatCentre, so its
            // object space is the centre-relative world space.
            ASSERT_TRUE(glm::all(glm::greaterThan(lampOffset, groom->GetBoundsMin())) &&
                        glm::all(glm::lessThan(lampOffset, groom->GetBoundsMax())))
                << "the lamp is outside the coat's box, so this case is the ordinary lamp case";
        }
        SetBodyCasts(false);
        Routing().m_CastShadows = false;
        Routing().m_ReceiveShadows = false;

        struct Arm
        {
            const char* Name;
            bool LocalLayers;
        };
        for (const Arm arm : { Arm{ "Atlas", false }, Arm{ "Vsm", true } })
        {
            ASSERT_TRUE(SetVsm(true, arm.LocalLayers));
            Routing().m_CastShadows = false;
            Routing().m_ReceiveShadows = false;
            const std::vector<u8> coatMask = DeriveCoatMask();
            ASSERT_FALSE(HasFatalFailure());
            Routing().m_ReceiveShadows = true;
            std::vector<u8> receiveOnly;
            Capture((TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_") + arm.Name + "PointInsideReceiveOnly", receiveOnly);
            Routing().m_CastShadows = true;
            std::vector<u8> routed;
            Capture((TestRenderBackend::EvidenceName("GroomSceneShadow") + "Forward_") + arm.Name + "PointInsideRouted", routed);
            ASSERT_FALSE(HasFatalFailure());
            const f64 receiveLuma = MeanLumaIn(receiveOnly, coatMask, true);
            const f64 routedLuma = MeanLumaIn(routed, coatMask, true);
            const u32 darkened = CountDifferingIn(routed, receiveOnly, coatMask, true);
            std::printf("[groom-scene-shadow] lamp inside the coat's box, %-5s: coat luma %.3f receiving -> %.3f "
                        "casting too (%u of %u coat px moved) | %u layer draws\n",
                        arm.Name, receiveLuma, routedLuma, darkened, CountMask(coatMask),
                        CasterStats().VirtualShadowLocalLayerDraws);
            std::fflush(stdout);
            ASSERT_GT(receiveLuma, 10.0) << arm.Name << ": the coat is already dark, so this case measures nothing";
            EXPECT_GT(routedLuma, receiveLuma * 0.8)
                << arm.Name << ": casting darkened the coat by more than a fifth with nothing but its own fur to "
                               "shadow it -- the coat is shadowing itself through the lamp's map";
            // Per pixel, the bar the other self-shadow cases hold. Through the
            // layers the exit point used to lie past the lamp: 821 of 24 886
            // coat pixels darkened (3.3%) before it stopped short of the lamp.
            EXPECT_LT(darkened, CountMask(coatMask) / 100u)
                << arm.Name << ": the coat's own fur in the lamp's map darkened it; the light-exit lookup reads "
                               "past the lamp";
        }
    }
} // namespace OloEngine::Tests
