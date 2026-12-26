#include "OloEnginePCH.h"
#include "PlaceholderAsset.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Asset/AssetManager.h"

namespace OloEngine
{
    std::unordered_map<AssetType, Ref<Asset>>& PlaceholderAssetManager::Placeholders()
    {
        static auto* s_Placeholders = new std::unordered_map<AssetType, Ref<Asset>>();
        return *s_Placeholders;
    }

    FMutex& PlaceholderAssetManager::Mutex()
    {
        static auto* s_Mutex = new FMutex();
        return *s_Mutex;
    }

    bool PlaceholderAssetManager::s_Initialized = false;

    // Reference count of live asset managers using the shared placeholder set
    // (guarded by Mutex()). Like the AssetImporter serializer registry,
    // this process-global must stay alive while ANY manager references it — a plain
    // bool let an older manager's destructor tear it down under a live new manager.
    static i32 s_PlaceholderInitRefCount = 0;

    //////////////////////////////////////////////////////////////////////////////////
    // PlaceholderTexture
    //////////////////////////////////////////////////////////////////////////////////

    PlaceholderTexture::PlaceholderTexture() : PlaceholderAsset(AssetType::Texture2D)
    {
        CreatePlaceholderTexture();
    }

    void PlaceholderTexture::CreatePlaceholderTexture()
    {
        // Create a 64x64 checkerboard pattern in magenta/black
        constexpr u32 size = 64;
        constexpr u32 checkerSize = 8;

        std::vector<u8> pixels(size * size * 4); // RGBA

        for (u32 y = 0; y < size; ++y)
        {
            for (u32 x = 0; x < size; ++x)
            {
                u32 index = (y * size + x) * 4;

                // Create checkerboard pattern
                bool isChecker = ((x / checkerSize) + (y / checkerSize)) % 2 == 0;

                if (isChecker)
                {
                    // Magenta
                    pixels[index + 0] = 255; // R
                    pixels[index + 1] = 0;   // G
                    pixels[index + 2] = 255; // B
                    pixels[index + 3] = 255; // A
                }
                else
                {
                    // Black
                    pixels[index + 0] = 0;   // R
                    pixels[index + 1] = 0;   // G
                    pixels[index + 2] = 0;   // B
                    pixels[index + 3] = 255; // A
                }
            }
        }

        TextureSpecification spec;
        spec.Width = size;
        spec.Height = size;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;

        m_Texture = Texture2D::Create(spec);
        if (m_Texture)
        {
            // The whole point of this asset is to be LOUD: a failed load should
            // shout magenta, not fail open. The pixels above used to be built
            // and then dropped on the floor ("Note: Data upload may require
            // additional API not available here" — stale; Texture2D::SetData
            // has been on the interface for as long as this class has existed),
            // so every placeholder in the engine was an UNINITIALISED texture.
            // In practice that samples as zeros, i.e. transparent black — which
            // does not read as "this asset is missing", it reads as "there is
            // nothing here". A decal whose texture path did not resolve had its
            // alpha zeroed and discarded every fragment, so the decal simply
            // vanished with nothing on screen to connect it to the three
            // "Failed to load asset" lines in the log.
            m_Texture->SetData(pixels.data(), static_cast<u32>(pixels.size()));
        }

        OLO_CORE_TRACE("PlaceholderTexture: Created {}x{} checkerboard texture", size, size);
    }

    //////////////////////////////////////////////////////////////////////////////////
    // PlaceholderMaterial
    //////////////////////////////////////////////////////////////////////////////////

    PlaceholderMaterial::PlaceholderMaterial() : PlaceholderAsset(AssetType::Material)
    {
        CreatePlaceholderMaterial();
    }

    void PlaceholderMaterial::CreatePlaceholderMaterial()
    {
        // A material needs a compiled shader, and a host with no graphics device
        // has none: the placeholder then stays empty, like the texture one.
        if (!RenderCommand::IsDeviceAvailable())
            return;

        m_Material = Ref<MaterialAsset>::Create();

        // Set distinctive placeholder material properties
        m_Material->SetAlbedoColor(glm::vec3(1.0f, 0.0f, 1.0f)); // Magenta
        m_Material->SetMetalness(0.0f);
        m_Material->SetRoughness(0.8f);
        m_Material->SetEmission(0.1f); // Slight glow to make it obvious

        // No lookup of another placeholder here: GetPlaceholderAsset holds its
        // mutex while it constructs this one, and the mutex is not recursive.

        OLO_CORE_TRACE("PlaceholderMaterial: Created placeholder material with magenta color");
    }

    //////////////////////////////////////////////////////////////////////////////////
    // PlaceholderMesh
    //////////////////////////////////////////////////////////////////////////////////

    PlaceholderMesh::PlaceholderMesh() : PlaceholderAsset(AssetType::Mesh)
    {
        CreatePlaceholderMesh();
    }

    void PlaceholderMesh::CreatePlaceholderMesh()
    {
        // Create a simple cube mesh as placeholder
        std::vector<Vertex> vertices = {
            // Front face
            { { -0.5f, -0.5f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
            { { 0.5f, -0.5f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
            { { 0.5f, 0.5f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
            { { -0.5f, 0.5f, 0.5f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } },

            // Back face
            { { -0.5f, -0.5f, -0.5f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 0.0f } },
            { { -0.5f, 0.5f, -0.5f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 1.0f } },
            { { 0.5f, 0.5f, -0.5f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f } },
            { { 0.5f, -0.5f, -0.5f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 0.0f } },
        };

        std::vector<u32> indices = {
            // Front face
            0, 1, 2, 2, 3, 0,
            // Back face
            4, 5, 6, 6, 7, 4,
            // Left face
            4, 0, 3, 3, 5, 4,
            // Right face
            1, 7, 6, 6, 2, 1,
            // Top face
            3, 2, 6, 6, 5, 3,
            // Bottom face
            4, 7, 1, 1, 0, 4
        };

        // Create MeshSource first, then create Mesh from it
        auto meshSource = Ref<MeshSource>::Create(vertices, indices);

        // A Mesh addresses its geometry THROUGH a submesh, and MeshSource's
        // (vertices, indices) constructor does not create one — so without this the
        // stand-in cube had no drawable range at all (GetIndexCount() == 0) and the
        // wrapping Mesh was not even IsValid(). Worse, Mesh's constructor used to assert
        // exactly this condition, so the placeholder built for a MISSING asset was itself
        // an abort: a fresh clone that had not run scripts\Fetch-Assets.ps1 died the
        // moment anything resolved an un-fetched handle (issue #694). Deliberately not
        // Build()ing: this is created lazily on the first unresolvable handle, which can
        // happen with no GL context (headless tests, the asset thread), and the draw path
        // already skips a mesh whose vertex array is null.
        Submesh cube;
        cube.m_BaseVertex = 0;
        cube.m_BaseIndex = 0;
        cube.m_MaterialIndex = 0;
        cube.m_VertexCount = static_cast<u32>(vertices.size());
        cube.m_IndexCount = static_cast<u32>(indices.size());
        meshSource->AddSubmesh(cube);

        m_Mesh = Ref<Mesh>::Create(meshSource, 0u);

        OLO_CORE_TRACE("PlaceholderMesh: Created placeholder cube mesh with {} vertices, {} indices",
                       vertices.size(), indices.size());
    }

    //////////////////////////////////////////////////////////////////////////////////
    // PlaceholderAudio
    //////////////////////////////////////////////////////////////////////////////////

    PlaceholderAudio::PlaceholderAudio() : PlaceholderAsset(AssetType::Audio)
    {
        CreatePlaceholderAudio();
    }

    void PlaceholderAudio::CreatePlaceholderAudio()
    {
        // For placeholder audio, we don't create an actual AudioSource since it requires a file path
        // Instead, we leave m_AudioSource as nullptr to indicate "no audio"
        // When a system tries to use this, it should check for nullptr and handle gracefully
        m_AudioSource = nullptr;

        OLO_CORE_TRACE("PlaceholderAudio: Created placeholder audio (null - no audio)");
    }

    //////////////////////////////////////////////////////////////////////////////////
    // PlaceholderAssetManager
    //////////////////////////////////////////////////////////////////////////////////

    void PlaceholderAssetManager::Initialize()
    {
        TUniqueLock<FMutex> lock(Mutex());

        // Reference-counted so overlapping manager lifetimes (editor project swap,
        // or back-to-back tests) keep the shared placeholder set alive. Only the
        // first live manager populates; later managers just add a reference.
        if (s_PlaceholderInitRefCount++ != 0)
            return;

        Placeholders().clear();
        s_Initialized = true;

        OLO_CORE_INFO("PlaceholderAssetManager: Initialized");
    }

    void PlaceholderAssetManager::Shutdown()
    {
        TUniqueLock<FMutex> lock(Mutex());

        // Reference-counted: only the last live manager tears the placeholder set
        // down, so an older manager's destructor can't clear it under a live one.
        if (s_PlaceholderInitRefCount == 0)
            return; // never initialized / already fully shut down
        if (--s_PlaceholderInitRefCount != 0)
            return; // other managers still using the placeholder set

        Placeholders().clear();
        s_Initialized = false;
    }

    Ref<Asset> PlaceholderAssetManager::GetPlaceholderAsset(AssetType type)
    {
        TUniqueLock<FMutex> lock(Mutex());

        if (!s_Initialized)
        {
            OLO_CORE_ERROR("PlaceholderAssetManager::GetPlaceholderAsset - Not initialized");
            return nullptr;
        }

        // Check if we already have a placeholder for this type
        if (auto it = Placeholders().find(type); it != Placeholders().end())
        {
            return it->second;
        }

        // Create new placeholder
        Ref<Asset> placeholder = CreatePlaceholderAsset(type);
        if (placeholder && MayKeepPlaceholder(type))
        {
            Placeholders()[type] = placeholder;
            OLO_CORE_TRACE("PlaceholderAssetManager: Created new placeholder for asset type {}",
                           AssetUtils::AssetTypeToString(type));
        }

        return placeholder;
    }

    bool PlaceholderAssetManager::MayKeepPlaceholder(AssetType type)
    {
        switch (type)
        {
            case AssetType::Texture2D:
            case AssetType::TextureCube:
            case AssetType::Material:
            case AssetType::Mesh:
            case AssetType::StaticMesh:
            case AssetType::MeshSource:
                return RenderCommand::IsDeviceAvailable();
            default:
                return true;
        }
    }

    bool PlaceholderAssetManager::IsPlaceholderAsset(const Ref<Asset>& asset)
    {
        if (!asset)
            return false;

        // Check if it's derived from PlaceholderAsset
        return asset.As<PlaceholderAsset>() != nullptr;
    }

    Ref<Asset> PlaceholderAssetManager::CreatePlaceholderAsset(AssetType type)
    {
        switch (type)
        {
            case AssetType::Texture2D:
            case AssetType::TextureCube:
                return Ref<PlaceholderTexture>::Create();

            case AssetType::Material:
                return Ref<PlaceholderMaterial>::Create();

            case AssetType::Mesh:
            case AssetType::StaticMesh:
            case AssetType::MeshSource:
                return Ref<PlaceholderMesh>::Create();

            case AssetType::Audio:
                return Ref<PlaceholderAudio>::Create();

            case AssetType::Scene:
            case AssetType::Prefab:
            case AssetType::EnvMap:
            case AssetType::Environment:
            case AssetType::Font:
            case AssetType::Script:
            case AssetType::ScriptFile:
            case AssetType::Shader:
            case AssetType::MeshCollider:
            case AssetType::AnimationClip:
            case AssetType::AnimationGraph:
            case AssetType::Model:
            case AssetType::Lightmap: // like LightProbeVolume: a missing bake just means "no baked GI"
            default:
                return Ref<GenericPlaceholder>::Create(type);
        }
    }

} // namespace OloEngine
