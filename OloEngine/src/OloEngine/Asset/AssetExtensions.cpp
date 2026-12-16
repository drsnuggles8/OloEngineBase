#include "OloEnginePCH.h"
#include "AssetExtensions.h"

#include "OloEngine/Core/Log.h"
#include <algorithm>
#include <cctype>
#include <unordered_set>
#include <mutex>

namespace OloEngine
{
    AssetType AssetExtensions::GetAssetTypeFromExtension(std::string_view extension)
    {
        std::call_once(s_InitFlag, InitializeExtensionMap);

        std::string normalizedExt = NormalizeExtension(std::string(extension));

        auto it = s_ExtensionMap.find(normalizedExt);
        return (it != s_ExtensionMap.end()) ? it->second : AssetType::None;
    }

    AssetType AssetExtensions::GetAssetTypeFromPath(const std::string& filepath)
    {
        std::string::size_type dotPos = filepath.find_last_of('.');
        if (dotPos == std::string::npos)
            return AssetType::None;

        std::string extension = filepath.substr(dotPos);
        return GetAssetTypeFromExtension(extension);
    }
    bool AssetExtensions::IsExtensionSupported(const std::string& extension)
    {
        return GetAssetTypeFromExtension(extension) != AssetType::None;
    }

    std::vector<std::string> AssetExtensions::GetExtensionsForAssetType(AssetType type)
    {
        std::call_once(s_InitFlag, InitializeExtensionMap);

        std::vector<std::string> extensions;
        extensions.reserve(s_ExtensionMap.size()); // Reserve capacity to optimize memory allocation

        for (const auto& [ext, assetType] : s_ExtensionMap)
        {
            if (assetType == type)
                extensions.push_back("." + ext);
        }

        std::ranges::sort(extensions);
        return extensions;
    }

    std::vector<std::string> AssetExtensions::GetAllSupportedExtensions()
    {
        std::call_once(s_InitFlag, InitializeExtensionMap);

        std::vector<std::string> extensions;
        extensions.reserve(s_ExtensionMap.size()); // Reserve capacity to optimize memory allocation

        for (const auto& [ext, type] : s_ExtensionMap)
        {
            extensions.push_back("." + ext);
        }

        std::ranges::sort(extensions);
        return extensions;
    }

    const std::unordered_map<std::string, AssetType>& AssetExtensions::GetExtensionMap()
    {
        std::call_once(s_InitFlag, InitializeExtensionMap);

        return s_ExtensionMap;
    }

    void AssetExtensions::InitializeExtensionMap()
    {
        s_ExtensionMap.clear();

        // OloEngine types (normalized without dots)
        s_ExtensionMap["oloscene"] = AssetType::Scene;
        // Native editor/MCP scenes. (.scene was an alias for .olo; removed in #1502.)
        s_ExtensionMap["olo"] = AssetType::Scene;
        s_ExtensionMap["olomesh"] = AssetType::Mesh;
        s_ExtensionMap["olosmesh"] = AssetType::StaticMesh;
        s_ExtensionMap["olomaterial"] = AssetType::Material;
        s_ExtensionMap["oloanimation"] = AssetType::AnimationClip;
        s_ExtensionMap["oloanimgraph"] = AssetType::AnimationGraph;
        s_ExtensionMap["oloprefab"] = AssetType::Prefab;
        s_ExtensionMap["olosoundc"] = AssetType::SoundConfig;
        s_ExtensionMap["olomc"] = AssetType::MeshCollider;
        s_ExtensionMap["olosoundgraph"] = AssetType::SoundGraph;
        s_ExtensionMap["oloparticle"] = AssetType::ParticleSystem;
        s_ExtensionMap["oloprobe"] = AssetType::LightProbeVolume;
        s_ExtensionMap["olodialogue"] = AssetType::DialogueTree;
        s_ExtensionMap["olosg"] = AssetType::ShaderGraph;
        s_ExtensionMap["olobt"] = AssetType::BehaviorTree;
        s_ExtensionMap["olofsm"] = AssetType::StateMachine;
        s_ExtensionMap["oloinstances"] = AssetType::InstancePlacement;
        s_ExtensionMap["olocine"] = AssetType::CinematicSequence;
        s_ExtensionMap["olofluid"] = AssetType::FluidSettings;
        s_ExtensionMap["oloxpcurve"] = AssetType::ExperienceCurve;
        s_ExtensionMap["oloskilltree"] = AssetType::SkillTreeDatabase;
        s_ExtensionMap["olocharclass"] = AssetType::CharacterClassDatabase;
        s_ExtensionMap["olovs"] = AssetType::VisualScript;
        s_ExtensionMap["olmap"] = AssetType::Lightmap;
        s_ExtensionMap["olotileset"] = AssetType::Tileset;
        s_ExtensionMap["oloskin"] = AssetType::SkinProfile;
        // Cooked hair/fur groom (#1232) — the import-time OUTPUT of
        // AlembicGroomImporter. Registered unconditionally, not behind
        // OLO_WITH_ALEMBIC: reading a .ologroom needs no Alembic, only
        // GroomSerializer (binary decode, no GPU resources). The SOURCE .abc
        // stays mapped to MeshSource below — an .abc is routed to a groom by
        // the importer detecting ICurves, not by its extension, because one
        // extension carries both schemas. The registry reads the archive too:
        // EditorAssetManager::GetRegistrationType does not register a
        // curves-only one (#1542).
        s_ExtensionMap["ologroom"] = AssetType::Groom;
        // Cooked groom-to-body binding (#1249) — the OUTPUT of
        // GroomBindingBuilder, cooked by GroomBindingCooker. Like .ologroom it
        // needs no importer dependency to read: the decode is pure binary.
        s_ExtensionMap["ologroombinding"] = AssetType::GroomBinding;
        // A game's content definitions (issue #1843), checked together by ContentDatabase.
        s_ExtensionMap["olotheme"] = AssetType::UITheme;
        s_ExtensionMap["olocontent"] = AssetType::ContentDefinitions;
        // Dense volumetric density grid (#724) — the cook-time OUTPUT of the
        // OpenVDB importer (OloEngine-VolumeCook, editor-only). Registered
        // unconditionally (not behind an OLO_WITH_* gate like the .abc/.usd*
        // entries below): reading a .olovol needs no OpenVDB, only
        // VolumeSerializer (pure binary decode + GPU upload). The SOURCE
        // .vdb format is intentionally NOT registered here — OloEngine never
        // links OpenVDB; the editor's content-browser import step recognizes
        // ".vdb" itself and invokes OloEngine-VolumeCook to produce the
        // .olovol this map resolves.
        s_ExtensionMap["olovol"] = AssetType::Volume;

        // Script files
        s_ExtensionMap["cs"] = AssetType::ScriptFile;

        // Mesh/animation source files
        s_ExtensionMap["fbx"] = AssetType::MeshSource;
        s_ExtensionMap["gltf"] = AssetType::MeshSource;
        s_ExtensionMap["glb"] = AssetType::MeshSource;
        s_ExtensionMap["obj"] = AssetType::MeshSource;
        s_ExtensionMap["dae"] = AssetType::MeshSource;
        s_ExtensionMap["vrm"] = AssetType::MeshSource;
        // Stanford PLY. Assimp has always read it; it simply was not registered, so the
        // scanning-repository meshes (the canonical multi-million-triangle geometry stress
        // assets, and the reason virtualized geometry exists) could not be imported at all.
        s_ExtensionMap["ply"] = AssetType::MeshSource;

        // Interchange formats (#655), each registered only when its translator is compiled in
        // (the OLO_WITH_* compile definitions; OLO_WITH_USD reaches only this file and the USD
        // importer's TUs, see OloEngine/CMakeLists.txt), so an extension never maps to a type
        // the build can't actually import.
#if defined(OLO_WITH_ALEMBIC)
        s_ExtensionMap["abc"] = AssetType::MeshSource; // Alembic geometry cache
#endif
#if defined(OLO_WITH_USD)
        s_ExtensionMap["usd"] = AssetType::MeshSource;  // OpenUSD (auto-detect crate/ascii)
        s_ExtensionMap["usda"] = AssetType::MeshSource; // USD ASCII
        s_ExtensionMap["usdc"] = AssetType::MeshSource; // USD crate (binary)
        s_ExtensionMap["usdz"] = AssetType::MeshSource; // USD package (zip)
#endif
#if defined(OLO_WITH_MATERIALX)
        s_ExtensionMap["mtlx"] = AssetType::Material; // MaterialX material document
#endif

        // Textures
        s_ExtensionMap["png"] = AssetType::Texture2D;
        s_ExtensionMap["jpg"] = AssetType::Texture2D;
        s_ExtensionMap["jpeg"] = AssetType::Texture2D;
        s_ExtensionMap["tga"] = AssetType::Texture2D;
        s_ExtensionMap["bmp"] = AssetType::Texture2D;
        // Offline block-compressed (BC7/BC5) texture container (#440). Loaded straight
        // into a GPU-compressed texture by TextureSerializer.
        s_ExtensionMap["olotex"] = AssetType::Texture2D;
        s_ExtensionMap["hdr"] = AssetType::EnvMap;
        s_ExtensionMap["exr"] = AssetType::EnvMap;

        // Audio
        s_ExtensionMap["wav"] = AssetType::Audio;
        s_ExtensionMap["ogg"] = AssetType::Audio;
        s_ExtensionMap["mp3"] = AssetType::Audio;
        s_ExtensionMap["flac"] = AssetType::Audio;

        // Fonts
        s_ExtensionMap["ttf"] = AssetType::Font;
        s_ExtensionMap["ttc"] = AssetType::Font;
        s_ExtensionMap["otf"] = AssetType::Font;

        OLO_CORE_INFO("AssetExtensions initialized with {} supported extensions", s_ExtensionMap.size());
    }

    std::string AssetExtensions::NormalizeExtension(const std::string& extension)
    {
        std::string normalized = extension;

        // Remove leading dot if present
        if (!normalized.empty() && normalized[0] == '.')
            normalized = normalized.substr(1);

        // Convert to lowercase
        std::ranges::transform(normalized, normalized.begin(),
                               [](unsigned char c)
                               { return std::tolower(c); });

        return normalized;
    }

} // namespace OloEngine
