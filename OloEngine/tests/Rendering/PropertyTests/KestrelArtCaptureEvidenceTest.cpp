// OLO_TEST_LAYER: L8
// KESTREL's art pipeline, the capture half of validation (#1930): every part of every
// *.oloassetspec under KestrelProject/Assets, imported through the editor asset manager in a
// project (so its shared material-library maps resolve), with the auto-LOD chain its saved import
// settings ask for, drawn by the real renderer. Per part: a four-angle turntable close up, and the
// asset at two of the strategy camera's distances (#1733's "station" 50 m and "slope" 250 m poses:
// 60 degrees down, 70 degree field of view). The scene without the asset is the reference: the
// asset must cover pixels at every pose, and every library map its glTF names must have loaded.
// Runs in both processes; the PNGs are the evidence a person looks at.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Asset/Validation/AssetValidation.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 960;
        constexpr u32 kHeight = 540;
        constexpr f32 kStrategyPitchDegrees = 60.0f;
        constexpr f32 kStrategyFovDegrees = 70.0f;

        fs::path KestrelDir()
        {
            return fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject";
        }

        std::vector<std::string> CommittedSpecs()
        {
            std::vector<std::string> out;
            const fs::path assets = KestrelDir() / "Assets";
            for (const FString& spec : AssetValidation::FindAssetSpecs(assets))
                out.push_back(fs::relative(fs::path(spec.ToStdString()), assets).generic_string());
            return out;
        }

        // The composite as an image, top row first.
        void WriteEvidence(const std::string& name, std::vector<u8> rgba, u32 w, u32 h)
        {
            // ReadbackComposite returns rows bottom-up in both processes (checked by looking at
            // the GL and Vulkan PNGs; DogPlayEvidenceTest flips the same way): turn them over.
            {
                for (u32 y = 0; y < h / 2; ++y)
                    std::swap_ranges(rgba.begin() + static_cast<std::ptrdiff_t>(y) * w * 4, rgba.begin() + static_cast<std::ptrdiff_t>(y + 1) * w * 4,
                                     rgba.begin() + static_cast<std::ptrdiff_t>(h - 1 - y) * w * 4);
            }
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            const fs::path out = dir / (name + ".png");
            EXPECT_NE(::stbi_write_png(out.string().c_str(), static_cast<int>(w), static_cast<int>(h), 4, rgba.data(), static_cast<int>(w) * 4), 0)
                << out.string();
        }

        // Pixels whose colour differs from the reference frame by more than a small threshold.
        sizet Coverage(const std::vector<u8>& frame, const std::vector<u8>& reference)
        {
            sizet count = 0;
            for (sizet i = 0; i + 3 < frame.size() && i + 3 < reference.size(); i += 4)
            {
                const int d = std::abs(frame[i] - reference[i]) + std::abs(frame[i + 1] - reference[i + 1]) + std::abs(frame[i + 2] - reference[i + 2]);
                if (d > 24)
                    ++count;
            }
            return count;
        }

        std::string Tidy(std::string text)
        {
            for (char& c : text)
            {
                if (!std::isalnum(static_cast<unsigned char>(c)))
                    c = '_';
            }
            return text;
        }
    } // namespace

    class KestrelArtCaptureEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<std::string>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            // A temporary project holding the models and the material library they share.
            m_Root = TempDir("kestrel-art") / "KestrelProject";
            for (const char* sub : { "Models", "Materials" })
            {
                fs::create_directories(m_Root / "Assets" / sub);
                fs::copy(KestrelDir() / "Assets" / sub, m_Root / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            m_PreviousProject = Project::GetActive();
            m_PreviousManager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ProjectConfig config;
            config.AssetDirectory = "Assets";
            ASSERT_TRUE(Project::NewInMemory(m_Root, config));
            m_Manager = Ref<EditorAssetManager>::Create();
            m_Manager->Initialize(false);
            Project::SetAssetManager(m_Manager);
            m_ProjectSet = true;

            Entity camera = GetScene().CreateEntity("Camera");
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            cam.Camera.SetPerspectiveVerticalFOV(glm::radians(kStrategyFovDegrees));
            cam.Camera.SetPerspectiveNearClip(0.1f);
            cam.Camera.SetPerspectiveFarClip(2000.0f);
            m_Camera = camera;

            Entity ground = GetScene().CreateEntity("Snow");
            ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource());
            auto& gt = ground.GetComponent<TransformComponent>();
            gt.Translation = { 0.0f, -0.5f, 0.0f };
            gt.Scale = { 1200.0f, 1.0f, 1200.0f };
            auto& snow = ground.AddComponent<MaterialComponent>().m_Material;
            snow.SetBaseColorFactor({ 0.80f, 0.83f, 0.88f, 1.0f });
            snow.SetRoughnessFactor(0.75f);
            snow.SetMetallicFactor(0.0f);

            Entity sun = GetScene().CreateEntity("WinterSun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Color = { 1.0f, 0.95f, 0.88f };
            dl.m_Intensity = 3.0f;
            dl.m_Direction = glm::normalize(glm::vec3(-0.45f, -0.6f, -0.65f));

            EnableRendering(kWidth, kHeight);
        }

        void TearDown() override
        {
            RendererAttachedTest::TearDown();
            m_Manager.Reset();
            if (m_ProjectSet)
                Project::RestoreActive(m_PreviousProject, m_PreviousManager);
        }

        // The camera at `distance` from `target`, `pitch` degrees down, `yaw` degrees round +Y.
        void Aim(const glm::vec3& target, f32 distance, f32 pitchDegrees, f32 yawDegrees)
        {
            const f32 pitch = glm::radians(pitchDegrees), yaw = glm::radians(yawDegrees);
            const glm::vec3 offset = distance * glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            auto& tc = m_Camera.GetComponent<TransformComponent>();
            tc.Translation = target + offset;
            tc.SetRotation(glm::quatLookAt(glm::normalize(-offset), glm::vec3(0.0f, 1.0f, 0.0f)));
        }

        std::vector<u8> Capture()
        {
            RunFrames(4);
            std::vector<u8> frame;
            u32 w = 0, h = 0;
            EXPECT_TRUE(ReadbackComposite(frame, w, h));
            EXPECT_EQ(w, kWidth);
            EXPECT_EQ(h, kHeight);
            return frame;
        }

        fs::path m_Root;
        Ref<EditorAssetManager> m_Manager;
        Ref<Project> m_PreviousProject;
        Ref<AssetManagerBase> m_PreviousManager;
        bool m_ProjectSet = false;
        Entity m_Camera;
    };

    TEST_P(KestrelArtCaptureEvidence, EveryPartDrawsTexturedAtTheTurntableAndStrategyPoses)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        struct ScopedRenderingPath
        {
            RenderingPath m_Previous = Renderer3D::GetRendererSettings().Path;
            ~ScopedRenderingPath()
            {
                Renderer3D::GetRendererSettings().Path = m_Previous;
                Renderer3D::ApplyRendererSettings();
            }
        } const restorePath;

        const fs::path specFile = m_Root / "Assets" / GetParam();
        const AssetValidation::AssetSpec spec = AssetValidation::LoadAssetSpec(specFile);
        for (const AssetValidation::PartSpec& part : spec.Parts)
        {
            const fs::path mesh(part.Mesh.ToStdString());
            const std::string name = mesh.stem().string();
            SCOPED_TRACE(name);
            const AssetHandle handle = m_Manager->ImportAsset(mesh);
            ASSERT_NE(static_cast<u64>(handle), 0u);
            const Ref<MeshSource> source = AssetManager::GetAsset<MeshSource>(handle);
            ASSERT_TRUE(source);
            ASSERT_FALSE(PlaceholderAssetManager::IsPlaceholderAsset(source));

            // Every map the glTF names loaded: the library maps resolve through ../ inside the project.
            // An OBJ keeps its materials in an .mtl beside it: there every material has a colour map.
            const bool isGltf = mesh.extension() == ".gltf";
            const nlohmann::json gltf = isGltf ? nlohmann::json::parse(std::ifstream(mesh)) : nlohmann::json{};
            sizet expectedMaps = 0, loadedMaps = 0;
            for (i32 submesh = 0; submesh < source->GetSubmeshes().Num(); ++submesh)
            {
                const Ref<Material> material = source->GetImportedMaterialForSubmesh(submesh);
                ASSERT_TRUE(material);
                if (!isGltf)
                {
                    const Ref<Texture2D> albedo = material->GetAlbedoMap();
                    EXPECT_TRUE(albedo && albedo->IsLoaded() && !PlaceholderAssetManager::IsPlaceholderAsset(albedo) && albedo->GetWidth() > 1)
                        << material->GetName().ToView() << ": its colour map did not load";
                    continue;
                }
                for (const auto& entry : gltf.at("materials"))
                {
                    if (entry.value("name", std::string()) != material->GetName().ToView() || !entry.contains("pbrMetallicRoughness") ||
                        !entry["pbrMetallicRoughness"].contains("baseColorTexture"))
                        continue;
                    ++expectedMaps;
                    const Ref<Texture2D> albedo = material->GetAlbedoMap();
                    if (albedo && albedo->IsLoaded() && !PlaceholderAssetManager::IsPlaceholderAsset(albedo) && albedo->GetWidth() > 1)
                        ++loadedMaps;
                    else
                        ADD_FAILURE() << material->GetName().ToView() << ": its library colour map did not load";
                }
            }
            EXPECT_EQ(loadedMaps, expectedMaps);

            // Bounds from the vertices the indices use: a skinned source's stored box is not
            // its bind-pose box.
            glm::vec3 lo(std::numeric_limits<f32>::max()), hi(-std::numeric_limits<f32>::max());
            for (const u32 index : source->GetIndices())
            {
                lo = glm::min(lo, source->GetVertices()[static_cast<i32>(index)].Position);
                hi = glm::max(hi, source->GetVertices()[static_cast<i32>(index)].Position);
            }
            const glm::vec3 centre = (lo + hi) * 0.5f;
            const f32 radius = std::max(0.5f, glm::length(hi - lo) * 0.5f);
            const f32 closeDistance = radius / std::tan(glm::radians(kStrategyFovDegrees * 0.5f)) * 1.15f;

            // References without the asset, then the asset placed at the origin.
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();
            struct Pose
            {
                std::string Name;
                f32 Distance, Pitch, Yaw;
                sizet MinPixels;
            };
            std::vector<Pose> poses;
            for (int k = 0; k < 4; ++k)
                poses.push_back({ "Turntable" + std::to_string(k), closeDistance, 25.0f, 35.0f + 90.0f * static_cast<f32>(k), kWidth * kHeight / 250 });
            // Close up the part fills the frame's height, but a thin one (a T-bar, a post, a
            // chair's hanger, a dead spruce) covers little of it: 0.4 % of the frame proves it draws. From 60
            // degrees up a hanging carrier is a speck, cream on snow: require 0.5 % of the projected box
            // only once the part's largest side spans 8 pixels or more.
            const auto strategyPixels = [&](f32 distance)
            {
                const f32 pixelsPerMetre = static_cast<f32>(kHeight) / (2.0f * distance * std::tan(glm::radians(kStrategyFovDegrees * 0.5f)));
                const f32 extent = std::max({ hi.x - lo.x, hi.y - lo.y, hi.z - lo.z }) * pixelsPerMetre;
                // Ground cover is modelled one unit tall and drawn at a hand's height, close to the camera.
                return extent < 8.0f || part.Kind == "GroundCover" ? sizet{ 0 } : static_cast<sizet>(std::max(1.0f, 0.005f * extent * extent));
            };
            poses.push_back({ "Station50m", 50.0f, kStrategyPitchDegrees, 20.0f, strategyPixels(50.0f) });
            poses.push_back({ "Slope250m", 250.0f, kStrategyPitchDegrees, 20.0f, strategyPixels(250.0f) });

            std::vector<std::vector<u8>> references;
            for (const Pose& pose : poses)
            {
                Aim(centre, pose.Distance, pose.Pitch, pose.Yaw);
                references.push_back(Capture());
                WriteEvidence(TestRenderBackend::EvidenceName("KestrelArtOff_" + Tidy(name)) + "Forward_" + pose.Name, references.back(), kWidth, kHeight);
            }

            Entity subject = GetScene().CreateEntity(name);
            subject.AddComponent<MeshComponent>(source);
            ModelImporter::EnsureAutoLODGroup(subject);
            EXPECT_TRUE(subject.HasComponent<LODGroupComponent>()) << "the saved import settings should give it an LOD chain";

            for (sizet i = 0; i < poses.size(); ++i)
            {
                const Pose& pose = poses[i];
                Aim(centre, pose.Distance, pose.Pitch, pose.Yaw);
                const std::vector<u8> frame = Capture();
                const sizet covered = Coverage(frame, references[i]);
                EXPECT_GE(covered, pose.MinPixels) << pose.Name << ": the asset covers too few pixels";
                WriteEvidence(TestRenderBackend::EvidenceName("KestrelArt_" + Tidy(name)) + "Forward_" + pose.Name, frame, kWidth, kHeight);
            }

            // The first turntable angle on the other two render paths.
            for (const auto& [path, pathName] : { std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" }, std::pair{ RenderingPath::Deferred, "Deferred" } })
            {
                Renderer3D::GetRendererSettings().Path = path;
                Renderer3D::ApplyRendererSettings();
                Aim(centre, poses[0].Distance, poses[0].Pitch, poses[0].Yaw);
                const std::vector<u8> frame = Capture();
                EXPECT_GE(Coverage(frame, references[0]), poses[0].MinPixels / 2) << pathName;
                WriteEvidence(TestRenderBackend::EvidenceName("KestrelArt_" + Tidy(name)) + pathName + "_Turntable0", frame, kWidth, kHeight);
            }
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();
            GetScene().DestroyEntity(subject);
        }
    }

    INSTANTIATE_TEST_SUITE_P(KestrelArt, KestrelArtCaptureEvidence, ::testing::ValuesIn(CommittedSpecs()),
                             [](const ::testing::TestParamInfo<std::string>& info)
                             { return Tidy(fs::path(info.param).replace_extension().generic_string()); });
} // namespace OloEngine::Tests
