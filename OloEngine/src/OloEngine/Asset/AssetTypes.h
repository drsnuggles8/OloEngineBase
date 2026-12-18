#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Assert.h"
#include <string>
#include <utility>

namespace OloEngine
{
    enum class AssetType : u16
    {
        None = 0,
        Scene = 1,
        Prefab = 2,
        Mesh = 3,
        StaticMesh = 4,
        MeshSource = 5,
        Material = 6,
        Texture2D = 7,
        TextureCube = 8,
        EnvMap = 9,
        Audio = 10,
        SoundConfig = 11,
        SpatializationConfig = 12,
        Font = 13,
        Script = 14,
        ScriptFile = 15,
        Shader = 16,
        MeshCollider = 17,
        SoundGraphSound = 18,
        AnimationClip = 19,
        AnimationGraph = 20,
        Model = 21,
        Environment = 22,
        SoundGraph = 23,
        ParticleSystem = 24,
        ComputeShader = 25,
        Terrain = 26,
        LightProbeVolume = 27,
        DialogueTree = 28,
        ShaderGraph = 29,
        NavMesh = 30,
        BehaviorTree = 31,
        StateMachine = 32,
        InstancePlacement = 33,
        CinematicSequence = 34,
        FluidSettings = 35,
        ExperienceCurve = 36,
        SkillTreeDatabase = 37,
        CharacterClassDatabase = 38,
        VisualScript = 39,
        Lightmap = 40,
        // Dense volumetric density grid (issue #724), cooked from an OpenVDB
        // source at editor/cook time into the engine-native .olovol format —
        // see OloEngine/src/OloEngine/Serialization/VolumeBinaryFormat.h. The
        // reader (VolumeSerializer) is pure CPU/GPU-upload, no OpenVDB
        // dependency; OpenVDB itself is confined to the editor-only
        // OloEngine-VolumeCook target.
        Volume = 41,
        // Texture atlas + per-tile metadata for the 2D tilemap system (issue
        // #646) — see OloEngine/src/OloEngine/Tilemap/Tileset.h.
        Tileset = 42,
        // Authored skin scattering parameters (issue #1231) — the asset a
        // MaterialKind::Skin material names. See
        // OloEngine/src/OloEngine/Renderer/SkinProfile.h.
        SkinProfile = 43,
        // Cooked hair/fur groom curves (issue #1232) — the engine-native
        // .ologroom produced from an Alembic ICurves archive at import time.
        // See OloEngine/src/OloEngine/Groom/GroomAsset.h. The SOURCE .abc maps
        // to MeshSource for polygon archives; a curve archive is routed to this
        // type by AlembicGroomImporter, because polygon Alembic import is not
        // curve support, and a curves-only archive is not registered at all
        // (EditorAssetManager::GetRegistrationType, #1542).
        Groom = 44,
        // Cooked groom-to-body binding (issue #1249) — the .ologroombinding
        // that says which triangle of an animated surface each curve of a groom
        // grows out of, and what frame that triangle had at bind time. See
        // OloEngine/src/OloEngine/Groom/GroomBinding.h. A relationship between
        // two assets, so it is its own asset rather than a section of either —
        // one groom can be bound to several bodies and vice versa.
        GroomBinding = 45,
        // A file of a game's content definitions (issue #1843): buildings, lift
        // types and the like, validated and fingerprinted together by
        // ContentDatabase. See OloEngine/src/OloEngine/Content/ContentDefinitionsAsset.h.
        ContentDefinitions = 46,
        UITheme = 47,
    };

    // If AssetType grows past UITheme, bump kMaxKnownValue in
    // OloEngine/tests/AssetExtensionsCoverageTest.cpp or that test will
    // silently skip the new entries.
    static_assert(std::to_underlying(AssetType::UITheme) == 47,
                  "AssetType::UITheme moved; update kMaxKnownValue in "
                  "AssetExtensionsCoverageTest.cpp to match the new max value.");

    enum class AssetFlag : u16
    {
        None = 0,
        Missing = OloBit16(0),
        Invalid = OloBit16(1)
    };

    // Bitwise operators for AssetFlag to enable flag operations
    inline AssetFlag operator|(AssetFlag lhs, AssetFlag rhs)
    {
        return static_cast<AssetFlag>(std::to_underlying(lhs) | std::to_underlying(rhs));
    }

    inline AssetFlag operator&(AssetFlag lhs, AssetFlag rhs)
    {
        return static_cast<AssetFlag>(std::to_underlying(lhs) & std::to_underlying(rhs));
    }

    inline AssetFlag operator^(AssetFlag lhs, AssetFlag rhs)
    {
        return static_cast<AssetFlag>(std::to_underlying(lhs) ^ std::to_underlying(rhs));
    }

    inline AssetFlag operator~(AssetFlag flag)
    {
        // Cast the ~ result back to the underlying type before re-wrapping: the
        // operand is integer-promoted to int, so without it the high bits set by
        // ~ would be narrowed implicitly (cpp:S853).
        return static_cast<AssetFlag>(static_cast<decltype(std::to_underlying(flag))>(~std::to_underlying(flag)));
    }

    inline AssetFlag& operator|=(AssetFlag& lhs, AssetFlag rhs)
    {
        lhs = lhs | rhs;
        return lhs;
    }

    inline AssetFlag& operator&=(AssetFlag& lhs, AssetFlag rhs)
    {
        lhs = lhs & rhs;
        return lhs;
    }

    inline AssetFlag& operator^=(AssetFlag& lhs, AssetFlag rhs)
    {
        lhs = lhs ^ rhs;
        return lhs;
    }

    /**
     * @brief Utility functions for asset type management
     */
    namespace AssetUtils
    {
        /**
         * @brief Convert AssetType enum to string representation
         * @param type The asset type to convert
         * @return String representation of the asset type
         */
        inline const char* AssetTypeToString(AssetType assetType)
        {
            switch (assetType)
            {
                case AssetType::None:
                    return "None";
                case AssetType::Scene:
                    return "Scene";
                case AssetType::Prefab:
                    return "Prefab";
                case AssetType::Mesh:
                    return "Mesh";
                case AssetType::StaticMesh:
                    return "StaticMesh";
                case AssetType::MeshSource:
                    return "MeshSource";
                case AssetType::Material:
                    return "Material";
                case AssetType::Texture2D:
                    return "Texture2D";
                case AssetType::TextureCube:
                    return "TextureCube";
                case AssetType::EnvMap:
                    return "EnvMap";
                case AssetType::Audio:
                    return "Audio";
                case AssetType::SoundConfig:
                    return "SoundConfig";
                case AssetType::SpatializationConfig:
                    return "SpatializationConfig";
                case AssetType::Font:
                    return "Font";
                case AssetType::Script:
                    return "Script";
                case AssetType::ScriptFile:
                    return "ScriptFile";
                case AssetType::Shader:
                    return "Shader";
                case AssetType::MeshCollider:
                    return "MeshCollider";
                case AssetType::SoundGraphSound:
                    return "SoundGraphSound";
                case AssetType::AnimationClip:
                    return "AnimationClip";
                case AssetType::AnimationGraph:
                    return "AnimationGraph";
                case AssetType::Model:
                    return "Model";
                case AssetType::Environment:
                    return "Environment";
                case AssetType::SoundGraph:
                    return "SoundGraph";
                case AssetType::ParticleSystem:
                    return "ParticleSystem";
                case AssetType::ComputeShader:
                    return "ComputeShader";
                case AssetType::Terrain:
                    return "Terrain";
                case AssetType::LightProbeVolume:
                    return "LightProbeVolume";
                case AssetType::DialogueTree:
                    return "DialogueTree";
                case AssetType::ShaderGraph:
                    return "ShaderGraph";
                case AssetType::NavMesh:
                    return "NavMesh";
                case AssetType::BehaviorTree:
                    return "BehaviorTree";
                case AssetType::StateMachine:
                    return "StateMachine";
                case AssetType::InstancePlacement:
                    return "InstancePlacement";
                case AssetType::CinematicSequence:
                    return "CinematicSequence";
                case AssetType::FluidSettings:
                    return "FluidSettings";
                case AssetType::ExperienceCurve:
                    return "ExperienceCurve";
                case AssetType::SkillTreeDatabase:
                    return "SkillTreeDatabase";
                case AssetType::CharacterClassDatabase:
                    return "CharacterClassDatabase";
                case AssetType::VisualScript:
                    return "VisualScript";
                case AssetType::Lightmap:
                    return "Lightmap";
                case AssetType::Volume:
                    return "Volume";
                case AssetType::Tileset:
                    return "Tileset";
                case AssetType::SkinProfile:
                    return "SkinProfile";
                case AssetType::Groom:
                    return "Groom";
                case AssetType::GroomBinding:
                    return "GroomBinding";
                case AssetType::ContentDefinitions:
                    return "ContentDefinitions";
                case AssetType::UITheme:
                    return "UITheme";
            }
            OLO_CORE_ASSERT(false, "Unknown Asset Type");
            return "None";
        }

        /**
         * @brief Convert string representation to AssetType enum
         * @param assetType String representation of the asset type
         * @return AssetType enum value, or AssetType::None if not found
         */
        inline AssetType AssetTypeFromString(const std::string& assetType)
        {
            if (assetType == "None")
                return AssetType::None;
            if (assetType == "Scene")
                return AssetType::Scene;
            if (assetType == "Prefab")
                return AssetType::Prefab;
            if (assetType == "Mesh")
                return AssetType::Mesh;
            if (assetType == "StaticMesh")
                return AssetType::StaticMesh;
            if (assetType == "MeshSource")
                return AssetType::MeshSource;
            if (assetType == "Material")
                return AssetType::Material;
            if (assetType == "Texture2D")
                return AssetType::Texture2D;
            if (assetType == "TextureCube")
                return AssetType::TextureCube;
            if (assetType == "EnvMap")
                return AssetType::EnvMap;
            if (assetType == "Audio")
                return AssetType::Audio;
            if (assetType == "SoundConfig")
                return AssetType::SoundConfig;
            if (assetType == "SpatializationConfig")
                return AssetType::SpatializationConfig;
            if (assetType == "Font")
                return AssetType::Font;
            if (assetType == "Script")
                return AssetType::Script;
            if (assetType == "ScriptFile")
                return AssetType::ScriptFile;
            if (assetType == "Shader")
                return AssetType::Shader;
            if (assetType == "MeshCollider")
                return AssetType::MeshCollider;
            if (assetType == "SoundGraphSound")
                return AssetType::SoundGraphSound;
            if (assetType == "AnimationClip")
                return AssetType::AnimationClip;
            // if (assetType == "AnimationController") return AssetType::AnimationController; // OBSOLETE. You need to re-import animated asset
            if (assetType == "AnimationGraph")
                return AssetType::AnimationGraph;
            if (assetType == "Model")
                return AssetType::Model;
            if (assetType == "Environment")
                return AssetType::Environment;
            if (assetType == "SoundGraph")
                return AssetType::SoundGraph;
            if (assetType == "ParticleSystem")
                return AssetType::ParticleSystem;
            if (assetType == "ComputeShader")
                return AssetType::ComputeShader;
            if (assetType == "Terrain")
                return AssetType::Terrain;
            if (assetType == "LightProbeVolume")
                return AssetType::LightProbeVolume;
            if (assetType == "DialogueTree")
                return AssetType::DialogueTree;
            if (assetType == "ShaderGraph")
                return AssetType::ShaderGraph;
            if (assetType == "NavMesh")
                return AssetType::NavMesh;
            if (assetType == "BehaviorTree")
                return AssetType::BehaviorTree;
            if (assetType == "StateMachine")
                return AssetType::StateMachine;
            if (assetType == "InstancePlacement")
                return AssetType::InstancePlacement;
            if (assetType == "CinematicSequence")
                return AssetType::CinematicSequence;
            if (assetType == "FluidSettings")
                return AssetType::FluidSettings;
            if (assetType == "ExperienceCurve")
                return AssetType::ExperienceCurve;
            if (assetType == "SkillTreeDatabase")
                return AssetType::SkillTreeDatabase;
            if (assetType == "CharacterClassDatabase")
                return AssetType::CharacterClassDatabase;
            if (assetType == "VisualScript")
                return AssetType::VisualScript;
            if (assetType == "Lightmap")
                return AssetType::Lightmap;
            if (assetType == "Volume")
                return AssetType::Volume;
            if (assetType == "Tileset")
                return AssetType::Tileset;
            if (assetType == "SkinProfile")
                return AssetType::SkinProfile;
            if (assetType == "Groom")
                return AssetType::Groom;
            if (assetType == "GroomBinding")
                return AssetType::GroomBinding;
            if (assetType == "ContentDefinitions")
                return AssetType::ContentDefinitions;
            if (assetType == "UITheme")
                return AssetType::UITheme;

            return AssetType::None;
        }

        /**
         * @brief Check if an asset type is a valid runtime type
         * @param type The asset type to check
         * @return True if the type is valid for runtime use
         */
        inline bool IsAssetTypeValid(AssetType type)
        {
            return type != AssetType::None;
        }
    } // namespace AssetUtils

} // namespace OloEngine
