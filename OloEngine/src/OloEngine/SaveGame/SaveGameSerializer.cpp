#include "OloEnginePCH.h"
#include "SaveGameSerializer.h"

#include "OloEngine/AI/AIComponents.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Animation/AnimationGraphComponent.h"
#include "OloEngine/Animation/AnimationClip.h"
#include "OloEngine/Animation/AnimationSystem.h"
#include "OloEngine/Animation/IKTargetComponent.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetComponents.h"
#include "OloEngine/Cinematic/CinematicComponent.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Dialogue/DialogueVariables.h"
#include "OloEngine/Gameplay/Abilities/AbilityComponents.h"
#include "OloEngine/Gameplay/Inventory/InventoryComponents.h"
#include "OloEngine/Gameplay/Quest/QuestComponents.h"
#include "OloEngine/Physics3D/JoltBody.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/SaveGame/ISaveable.h"
#include "OloEngine/SaveGame/SaveGameComponentSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/PrimitiveMesh.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UIDataLayer.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Scene/Streaming/StreamingVolumeComponent.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Templates/UnrealTemplate.h"

#include <box2d/box2d.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>

namespace OloEngine
{
    // ========================================================================
    // Macro helpers for component capture/restore
    // ========================================================================

    // Sentinel value: typeHash==0 signals end of an entity's component list
    static constexpr u32 kEndOfEntityMarker = 0;

    // Reserved typeHash for ISaveable custom state blob
    static constexpr u32 kSaveableTypeHash = 0x53415645; // "SAVE"
    // A native game module's component block (issue #1731): the block's payload is
    // the FNV-1a hash of the module's name, the module component's own save-game
    // hash, then its bytes. The module hash keeps a same-named component of another
    // module (whose layout may differ) from being read as this one. The wrapper
    // keeps module hashes out of the engine's block-id space (a module component
    // can never be matched as an engine one), and it lets a load tell a module block
    // it cannot restore from an engine type it does not know: the first fails the
    // load, the second is skipped for forward compatibility.
    static constexpr u32 kGameModuleBlockHash = 0x474D4F44; // "GMOD"
    static constexpr u32 kGameContentMarker = 0x47434F4E;   // "GCON"
    static constexpr u32 kGameModuleMarker = 0x474D4844;    // "GMHD"

    // The payload's module header (#1755): which module wrote the save, under
    // which save version, and the state digest of the world as saved. Written
    // first, so a load refuses another module or version before reading more.
    struct SavedGameModuleHeader
    {
        FString ModuleName;
        u32 SaveVersion = 0;
        std::optional<GameStateDigest> Digest;
    };

    static void SerializeGameModuleHeader(FArchive& ar, SavedGameModuleHeader& header)
    {
        ar << header.ModuleName << header.SaveVersion;
        u8 hasDigest = header.Digest.has_value() ? 1 : 0;
        ar << hasDigest;
        if (ar.IsLoading())
        {
            if (hasDigest > 1)
            {
                ar.SetError();
                return;
            }
            header.Digest = hasDigest ? std::optional<GameStateDigest>(GameStateDigest{}) : std::nullopt;
        }
        if (!header.Digest)
            return;
        GameStateDigest& digest = *header.Digest;
        FString scheme(std::string_view(digest.Scheme));
        u8 hasSchema = digest.SchemaFingerprint.has_value() ? 1 : 0;
        u64 schema = digest.SchemaFingerprint.value_or(0);
        ar << scheme << digest.Version << digest.Value << hasSchema << schema;
        if (ar.IsLoading())
        {
            digest.Scheme = scheme.ToStdString();
            digest.SchemaFingerprint = hasSchema ? std::optional<u64>(schema) : std::nullopt;
            if (hasSchema > 1)
                ar.SetError();
        }
    }

    // A component block the reader would refuse is never written (#1979). `bytes`
    // counts everything after the block's typeHash and size fields, framing
    // included: a module block's two identifying hashes count. The capture fails
    // before the save is published, naming the component.
    static void ReportOversizedBlock(std::string_view component, UUID entity, u64 bytes)
    {
        OLO_CORE_ERROR("[SaveGameSerializer] {} on entity {} serializes to a {}-byte save-game block; a block "
                       "holds at most {} bytes, so the reader would refuse it. The save was not written.",
                       component, static_cast<u64>(entity), bytes, SaveGameSerializer::kMaxComponentBlockBytes);
    }

// Save: serialize a component with typeHash + dataSize for skip-ability
#define SAVE_COMPONENT(ComponentType, entity, writer)                       \
    if ((entity).HasComponent<ComponentType>())                             \
    {                                                                       \
        auto& comp = (entity).GetComponent<ComponentType>();                \
        constexpr u32 typeHash = Hash::GenerateFNVHash(#ComponentType);     \
        /* Serialize to temp buffer to measure size */                      \
        std::vector<u8> compBuf;                                            \
        {                                                                   \
            FMemoryWriter cw(compBuf);                                      \
            cw.ArIsSaveGame = true;                                         \
            SaveGameComponentSerializer::Serialize(cw, comp);               \
            if (cw.IsError())                                               \
            {                                                               \
                (writer).SetError();                                        \
                break;                                                      \
            }                                                               \
        }                                                                   \
        if (compBuf.size() > SaveGameSerializer::kMaxComponentBlockBytes)   \
        {                                                                   \
            ReportOversizedBlock(#ComponentType, (entity).GetUUID(),        \
                                 compBuf.size());                           \
            (writer).SetError();                                            \
            break;                                                          \
        }                                                                   \
        u32 dataSize = static_cast<u32>(compBuf.size());                    \
        u32 hashToWrite = typeHash;                                         \
        (writer) << hashToWrite << dataSize;                                \
        if (dataSize > 0)                                                   \
        {                                                                   \
            (writer).Serialize(compBuf.data(), static_cast<i64>(dataSize)); \
        }                                                                   \
    }

// Load: try to match typeHash and deserialize, or skip
#define LOAD_COMPONENT(ComponentType, entity, typeHashVar, dataBuf)                                              \
    if ((typeHashVar) == Hash::GenerateFNVHash(#ComponentType))                                                  \
    {                                                                                                            \
        bool wasAdded = !(entity).HasComponent<ComponentType>();                                                 \
        auto& comp = wasAdded                                                                                    \
                         ? (entity).AddComponent<ComponentType>()                                                \
                         : (entity).GetComponent<ComponentType>();                                               \
        FMemoryReader cr(dataBuf);                                                                               \
        cr.ArIsSaveGame = true;                                                                                  \
        SaveGameComponentSerializer::Serialize(cr, comp);                                                        \
        if (cr.IsError() || cr.Tell() != static_cast<i64>((dataBuf).size()))                                     \
        {                                                                                                        \
            OLO_CORE_WARN("[SaveGameSerializer] Incomplete deserialization of " #ComponentType " ({}/{} bytes)", \
                          cr.Tell(), (dataBuf).size());                                                          \
            if (wasAdded)                                                                                        \
            {                                                                                                    \
                (entity).RemoveComponent<ComponentType>();                                                       \
            }                                                                                                    \
            loadFailed = true;                                                                                   \
        }                                                                                                        \
        else                                                                                                     \
        {                                                                                                        \
            matched = true;                                                                                      \
        }                                                                                                        \
    }

    // ========================================================================
    // Scene Settings serialization helpers
    // ========================================================================

    static void SerializePostProcessSettings(FArchive& ar, PostProcessSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Tonemap << s.Exposure << s.Gamma;
        ar << s.BloomEnabled << s.BloomThreshold << s.BloomIntensity << s.BloomIterations;
        ar << s.VignetteEnabled << s.VignetteIntensity << s.VignetteSmoothness;
        ar << s.ChromaticAberrationEnabled << s.ChromaticAberrationIntensity;
        ar << s.FXAAEnabled;
        ar << s.DOFEnabled << s.DOFFocusDistance << s.DOFFocusRange << s.DOFBokehRadius;
        ar << s.MotionBlurEnabled << s.MotionBlurStrength << s.MotionBlurSamples;
        ar << s.ColorGradingEnabled;
        ar << s.SSAOEnabled << s.SSAORadius << s.SSAOBias << s.SSAOIntensity;
        ar << s.SSAOSamples << s.SSAODebugView;
        // Auto-exposure / eye adaptation (save format v2+).
        ar << s.AutoExposureEnabled;
        ar << s.AutoExposureMinLogLuminance << s.AutoExposureMaxLogLuminance;
        ar << s.AutoExposureSpeedUp << s.AutoExposureSpeedDown;
        ar << s.AutoExposureCompensation;
        ar << s.AutoExposureMinExposure << s.AutoExposureMaxExposure;
        if (ar.IsLoading())
        {
            // Floats read from disk must be finite and ordered (CLAUDE.md
            // float-validation rule); shared with the scene-YAML loader.
            SanitizeAutoExposure(s);
        }
    }

    static void SerializeSnowSettings(FArchive& ar, SnowSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled;
        ar << s.HeightStart << s.HeightFull << s.SlopeStart << s.SlopeFull;
        ar << s.Albedo << s.Roughness;
        ar << s.SSSColor << s.SSSIntensity;
        ar << s.SparkleIntensity << s.SparkleDensity << s.SparkleScale;
        ar << s.NormalPerturbStrength << s.WindDriftFactor;
        ar << s.SSSBlurEnabled << s.SSSBlurRadius << s.SSSBlurFalloff;
        // NOT SERIALIZED, like the fog fields below: SnowSettings::Surface
        // (issue #2165). It is authored scene state, so a restore keeps the
        // loaded scene's, and the map it shows is rebuilt by the game.
    }

    static void SerializeFogSettings(FArchive& ar, FogSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.Mode << s.Color << s.Density;
        ar << s.Start << s.End << s.HeightFalloff << s.HeightOffset << s.MaxOpacity;
        ar << s.EnableScattering << s.RayleighStrength << s.MieStrength << s.MieDirectionality;
        ar << s.RayleighColor << s.SunIntensity;
        ar << s.EnableVolumetric << s.VolumetricSamples << s.AbsorptionCoefficient;
        ar << s.EnableNoise << s.NoiseScale << s.NoiseSpeed << s.NoiseIntensity;
        ar << s.EnableLightShafts << s.LightShaftIntensity;
        // NOT SERIALIZED, deliberately: FogSettings' three volumetric
        // self-shadow fields (issue #723), AirShare and LowSunDensity (issue
        // #2173). They are authored scene state,
        // persisted by SceneSerializer, and RestoreSceneState seeds its settings
        // structs from the LIVE scene, so a field this archive does not carry
        // keeps the value the scene was loaded with.
    }

    static void SerializeWindSettings(FArchive& ar, WindSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.Direction << s.Speed;
        ar << s.GustStrength << s.GustFrequency;
        ar << s.TurbulenceIntensity << s.TurbulenceScale;
    }

    static void SerializeSnowAccumulationSettings(FArchive& ar, SnowAccumulationSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.AccumulationRate << s.MaxDepth << s.MeltRate << s.RestorationRate;
        ar << s.DisplacementScale;
        ar << s.ClipmapResolution << s.ClipmapExtent << s.NumClipmapRings;
        ar << s.SnowDensity;
    }

    static void SerializeSnowEjectaSettings(FArchive& ar, SnowEjectaSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.ParticlesPerDeform << s.EjectaSpeed << s.SpeedVariance;
        ar << s.UpwardBias << s.LifetimeMin << s.LifetimeMax;
        ar << s.InitialSize << s.SizeVariance;
        ar << s.GravityScale << s.DragCoefficient;
        ar << s.Color << s.VelocityThreshold;
        ar << s.MaxParticles << s.WindInfluence;
        ar << s.NoiseStrength << s.NoiseFrequency;
        ar << s.GroundY << s.CollisionBounce << s.CollisionFriction;
    }

    static void SerializeSkinDiffusionSettings(FArchive& ar, SkinDiffusionSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.Quality << s.DepthRejectionScale << s.RadiusScale;
        if (ar.IsLoading())
        {
            // Untrusted input: an unknown tier and a non-finite or wild float
            // fall back to the default or clamp, as in the scene YAML loader.
            if (!IsValidSkinDiffusionQuality(static_cast<i32>(s.Quality)))
            {
                s.Quality = SkinDiffusionQuality::Medium;
            }
            s.DepthRejectionScale = std::isfinite(s.DepthRejectionScale) ? std::clamp(s.DepthRejectionScale, 0.1f, 8.0f) : 2.0f;
            s.RadiusScale = std::isfinite(s.RadiusScale) ? std::clamp(s.RadiusScale, 0.0f, 4.0f) : 1.0f;
        }
    }

    static void SerializePrecipitationSettings(FArchive& ar, PrecipitationSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.Type << s.Intensity << s.TransitionSpeed;
        ar << s.BaseEmissionRate << s.MaxParticlesNearField << s.MaxParticlesFarField;
        ar << s.NearFieldExtent << s.NearFieldParticleSize << s.NearFieldSizeVariance;
        ar << s.NearFieldSpeedMin << s.NearFieldSpeedMax << s.NearFieldLifetime;
        ar << s.FarFieldExtent << s.FarFieldParticleSize;
        ar << s.FarFieldSpeedMin << s.FarFieldSpeedMax << s.FarFieldLifetime << s.FarFieldAlphaMultiplier;
        // WindDriftLimit, FallsDownTheScreen, SnowFallSpeed and MotionStreaks are the scene's own, like its camera: a loaded game keeps what the scene file says.
        ar << s.GravityScale << s.WindInfluence << s.DragCoefficient;
        ar << s.TurbulenceStrength << s.TurbulenceFrequency;
        ar << s.GroundCollisionEnabled << s.GroundY << s.CollisionBounce << s.CollisionFriction;
        ar << s.FeedAccumulation << s.AccumulationFeedRate;
        ar << s.ScreenStreaksEnabled << s.ScreenStreakIntensity << s.ScreenStreakLength;
        ar << s.LensImpactsEnabled << s.LensImpactRate << s.LensImpactLifetime << s.LensImpactSize;
        ar << s.LODNearDistance << s.LODFarDistance << s.FrameBudgetMs;
        ar << s.ParticleColor << s.ColorVariance << s.RotationSpeed;
    }

    static void SerializeStreamingSettings(FArchive& ar, StreamingSettings& s)
    {
        OLO_PROFILE_FUNCTION();
        ar << s.Enabled << s.DefaultLoadRadius << s.DefaultUnloadRadius;
        ar << s.MaxLoadedRegions << s.RegionDirectory;
        ar << s.MaxResidentMegabytes << s.MaxAdmittedMegabytesPerFrame; // #1365 byte budgets
        ar << s.RepresentationResidentMegabytes << s.RepresentationUploadMegabytesPerFrame << s.RepresentationStagingMegabytes;
        if (ar.IsLoading())
        {
            // A save file is untrusted input: a NaN, infinite or negative budget is
            // "no budget", exactly as the scene YAML loader treats it.
            s.MaxResidentMegabytes = SanitizeStreamingBudgetMegabytes(s.MaxResidentMegabytes);
            s.MaxAdmittedMegabytesPerFrame = SanitizeStreamingBudgetMegabytes(s.MaxAdmittedMegabytesPerFrame);
            s.RepresentationResidentMegabytes = SanitizeStreamingBudgetMegabytes(s.RepresentationResidentMegabytes);
            s.RepresentationUploadMegabytesPerFrame = SanitizeStreamingBudgetMegabytes(s.RepresentationUploadMegabytesPerFrame);
            s.RepresentationStagingMegabytes = SanitizeStreamingBudgetMegabytes(s.RepresentationStagingMegabytes);
        }
    }

    // The scene's dialogue variables: the flags and counters scripts set and
    // dialogue condition nodes read. Without them a Continue reset every branch
    // a conversation had unlocked. Written sorted by key so a save is
    // byte-stable; each value carries its variant index.
    static void SerializeDialogueVariables(FArchive& ar, DialogueVariables& variables)
    {
        OLO_PROFILE_FUNCTION();
        static constexpr u32 kMaxVariables = 65'536;
        enum : u8
        {
            kBool = 0,
            kInt = 1,
            kFloat = 2,
            kString = 3
        };
        static_assert(std::is_same_v<std::variant_alternative_t<kBool, DialogueVariableValue>, bool> &&
                          std::is_same_v<std::variant_alternative_t<kInt, DialogueVariableValue>, i32> &&
                          std::is_same_v<std::variant_alternative_t<kFloat, DialogueVariableValue>, f32> &&
                          std::is_same_v<std::variant_alternative_t<kString, DialogueVariableValue>, FString>,
                      "the save writes DialogueVariableValue's variant index");

        if (ar.IsLoading())
        {
            u32 count = 0;
            ar << count;
            if (ar.IsError() || count > kMaxVariables)
            {
                ar.SetError();
                return;
            }
            DialogueVariables loaded;
            for (u32 i = 0; i < count; ++i)
            {
                std::string key;
                u8 type = 0;
                ar << key << type;
                if (ar.IsError())
                    return;
                switch (type)
                {
                    case kBool:
                    {
                        bool value = false;
                        ar << value;
                        loaded.SetBool(key, value);
                        break;
                    }
                    case kInt:
                    {
                        i32 value = 0;
                        ar << value;
                        loaded.SetInt(key, value);
                        break;
                    }
                    case kFloat:
                    {
                        f32 value = 0.0f;
                        ar << value;
                        loaded.SetFloat(key, std::isfinite(value) ? value : 0.0f);
                        break;
                    }
                    case kString:
                    {
                        std::string value;
                        ar << value;
                        loaded.SetString(key, value);
                        break;
                    }
                    default:
                        ar.SetError();
                        return;
                }
                if (ar.IsError())
                    return;
            }
            variables = std::move(loaded);
            return;
        }

        if (variables.GetAll().size() > kMaxVariables)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] {} dialogue variables, more than the {} a save can hold; the save is refused",
                           variables.GetAll().size(), kMaxVariables);
            ar.SetError();
            return;
        }
        TArray<const std::pair<const std::string, DialogueVariableValue>*> entries;
        entries.Reserve(static_cast<i32>(variables.GetAll().size()));
        for (const auto& entry : variables.GetAll())
            entries.Add(&entry);
        std::ranges::sort(entries, {}, [](const auto* entry)
                          { return std::string_view(entry->first); });
        u32 count = static_cast<u32>(entries.Num());
        ar << count;
        for (const auto* entry : entries)
        {
            std::string key = entry->first;
            u8 type = static_cast<u8>(entry->second.index());
            ar << key << type;
            std::visit([&ar](const auto& value)
                       {
                           auto copy = value;
                           ar << copy; },
                       entry->second);
        }
    }

    // ========================================================================
    // Framed settings blocks
    // ========================================================================

    // Each scene-settings struct is written as {u32 byteCount, payload}, the same
    // framing a component block has. The reader hands the payload to a bounded
    // sub-archive and requires it to be consumed exactly, so a truncated save, or
    // a struct whose writer and reader disagree by one field, fails naming the
    // struct instead of shifting every later read (#1498).
    template<typename SerializeFn>
    static void WriteSettingsBlock(FMemoryWriter& writer, SerializeFn&& serialize)
    {
        std::vector<u8> block;
        {
            FMemoryWriter blockWriter(block);
            blockWriter.ArIsSaveGame = true;
            serialize(blockWriter);
            if (blockWriter.IsError())
            {
                // A block that refused to write (e.g. more dialogue variables
                // than the reader accepts) fails the whole capture, as a
                // component block does, instead of saving a file no load reads.
                writer.SetError();
                return;
            }
        }
        u32 byteCount = static_cast<u32>(block.size());
        writer << byteCount;
        if (byteCount > 0)
        {
            writer.Serialize(block.data(), static_cast<i64>(byteCount));
        }
    }

    template<typename SerializeFn>
    [[nodiscard]] static bool ReadSettingsBlock(FMemoryReader& reader, const char* name, SerializeFn&& serialize)
    {
        u32 byteCount = 0;
        reader << byteCount;
        // The declared length is bounded by what the reader still holds, so a corrupt length
        // fails here instead of allocating it; the writer puts no cap on a block's size.
        if (reader.IsError() || static_cast<i64>(byteCount) > reader.TotalSize() - reader.Tell())
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Settings block '{}' declares {} bytes, more than the save holds "
                           "(truncated or corrupt save)",
                           name, byteCount);
            return false;
        }
        std::vector<u8> block(byteCount);
        if (byteCount > 0)
        {
            reader.Serialize(block.data(), static_cast<i64>(byteCount));
        }
        if (reader.IsError())
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Settings block '{}' is truncated: {} bytes declared", name, byteCount);
            return false;
        }
        FMemoryReader blockReader(block);
        blockReader.ArIsSaveGame = true;
        serialize(blockReader);
        if (blockReader.IsError() || blockReader.Tell() != static_cast<i64>(byteCount))
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Settings block '{}' read {} of {} bytes; the save does not match "
                           "this build's layout",
                           name, blockReader.Tell(), byteCount);
            return false;
        }
        return true;
    }

    // ========================================================================
    // CaptureSceneState
    // ========================================================================

    std::vector<u8> SaveGameSerializer::CaptureSceneState(Scene& scene, u32* outEntityCount)
    {
        OLO_PROFILE_FUNCTION();

        std::vector<u8> buffer;
        FMemoryWriter writer(buffer);
        writer.ArIsSaveGame = true;

        // The module header (#1755): the module, its save version, and the digest
        // a load must reproduce before it replaces the world in play.
        if (const auto* module = GameModuleHost::GetActive())
        {
            SavedGameModuleHeader header;
            header.ModuleName = FString(std::string_view(module->GetModuleName()));
            header.SaveVersion = module->GetSaveVersion();
            if (const auto& digest = module->GetStateDigest())
                header.Digest = digest(scene);
            u32 marker = kGameModuleMarker;
            writer << marker;
            WriteSettingsBlock(writer, [&header](FArchive& ar)
                               { SerializeGameModuleHeader(ar, header); });
        }

        // Snapshot the world's pin. The project may already offer newer content.
        if (const auto* module = GameModuleHost::GetActive(); module && !module->GetContentTypes().empty())
        {
            scene.PinGameContent();
            const auto content = GameModuleHost::GetSceneContentFingerprint(scene);
            if (!content)
            {
                OLO_CORE_ERROR("[SaveGameSerializer] Cannot save a world whose required game content is unavailable.");
                return {};
            }
            u32 marker = kGameContentMarker;
            writer << marker;
            WriteSettingsBlock(writer, [&content](FArchive& ar)
                               {
                                   FString fingerprint(content->ToString());
                                   ar << fingerprint; });
        }

        // --- Scene settings ---
        u32 settingsMarker = 0x53455453; // "SETS"
        writer << settingsMarker;

        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializePostProcessSettings(ar, scene.m_PostProcessSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeSnowSettings(ar, scene.m_SnowSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeFogSettings(ar, scene.m_FogSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeWindSettings(ar, scene.m_WindSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeSnowAccumulationSettings(ar, scene.m_SnowAccumulationSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeSnowEjectaSettings(ar, scene.m_SnowEjectaSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeSkinDiffusionSettings(ar, scene.m_SkinDiffusionSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializePrecipitationSettings(ar, scene.m_PrecipitationSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeStreamingSettings(ar, scene.m_StreamingSettings); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { SerializeDialogueVariables(ar, scene.m_DialogueVariables); });
        WriteSettingsBlock(writer, [&scene](FArchive& ar)
                           { ar << scene.m_WorldOrigin; });
        if (writer.IsError())
        {
            // A settings block refused to write. Stop before the entity pass and
            // its script ISaveable callbacks run for a save that cannot happen.
            return {};
        }

        // --- Entities ---
        u32 entitiesMarker = 0x454E5453; // "ENTS"
        writer << entitiesMarker;

        // Snapshot runtime physics velocities into component fields before serialization
        // 2D: read from Box2D runtime bodies
        if (b2World_IsValid(scene.m_PhysicsWorld))
        {
            auto rb2dView = scene.m_Registry.view<Rigidbody2DComponent>();
            for (auto e : rb2dView)
            {
                auto& rb2d = rb2dView.get<Rigidbody2DComponent>(e);
                if (b2Body_IsValid(rb2d.RuntimeBody))
                {
                    b2Vec2 linVel = b2Body_GetLinearVelocity(rb2d.RuntimeBody);
                    rb2d.LinearVelocity = { linVel.x, linVel.y };
                    rb2d.AngularVelocity = b2Body_GetAngularVelocity(rb2d.RuntimeBody);
                }
            }
        }
        // 3D: read from Jolt runtime bodies into temporaries, then write to component,
        // serialize, and restore the original "initial" values afterwards.
        struct Rigidbody3DVelocityBackup
        {
            entt::entity Entity;
            glm::vec3 LinearVelocity;
            glm::vec3 AngularVelocity;
        };
        std::vector<Rigidbody3DVelocityBackup> rb3dBackups;
        if (auto* joltScene = scene.GetPhysicsScene(); joltScene && joltScene->IsInitialized())
        {
            auto rb3dView = scene.m_Registry.view<Rigidbody3DComponent>();
            for (auto e : rb3dView)
            {
                auto& rb3d = rb3dView.get<Rigidbody3DComponent>(e);
                Entity ent = { e, &scene };
                if (auto body = joltScene->GetBody(ent))
                {
                    rb3dBackups.push_back({ e, rb3d.m_InitialLinearVelocity, rb3d.m_InitialAngularVelocity });
                    rb3d.m_InitialLinearVelocity = body->GetLinearVelocity();
                    rb3d.m_InitialAngularVelocity = body->GetAngularVelocity();
                }
            }
        }

        // Runtime-owned entities (the dialogue UI, captions, debris…) are rebuilt
        // by their systems after Continue, so the save never carries them, nor
        // anything parented under them (#1712). Scene::CollectRuntimeOwned applies
        // the same rule as Scene::IsRuntimeOwned, in one O(N) pass.
        auto view = scene.GetAllEntitiesWith<IDComponent>();
        const std::unordered_set<u64> runtimeOwned = scene.CollectRuntimeOwned();
        const auto isRuntimeOwned = [&runtimeOwned](UUID child)
        {
            return runtimeOwned.contains(static_cast<u64>(child));
        };

        // A saved parent's child list is written without its runtime-owned
        // children, so the saved hierarchy names no missing entity. The live
        // list is put back as soon as that entity's components are written,
        // before any script callback can observe it.
        struct ScrubbedChildList
        {
            RelationshipComponent* Component = nullptr;
            TArray<UUID> Live;
            ScrubbedChildList() = default;
            ScrubbedChildList(const ScrubbedChildList&) = delete;
            ScrubbedChildList& operator=(const ScrubbedChildList&) = delete;
            ~ScrubbedChildList()
            {
                if (Component)
                    Component->m_Children = MoveTemp(Live);
            }
        };

        u32 entityCount = static_cast<u32>(view.size() - runtimeOwned.size());
        writer << entityCount;
        if (outEntityCount)
            *outEntityCount = entityCount;

        // Serialize each entity
        for (auto entityHandle : view)
        {
            Entity entity = { entityHandle, &scene };
            if (runtimeOwned.contains(static_cast<u64>(entity.GetUUID())))
            {
                continue;
            }

            // Write UUID first (always present via IDComponent)
            const auto& id = entity.GetComponent<IDComponent>();
            UUID uuid = id.ID;
            writer << uuid;

            {
                ScrubbedChildList scrubbed;
                if (!runtimeOwned.empty() && entity.HasComponent<RelationshipComponent>())
                {
                    auto& relationship = entity.GetComponent<RelationshipComponent>();
                    if (std::ranges::any_of(relationship.m_Children, isRuntimeOwned))
                    {
                        scrubbed.Component = &relationship;
                        scrubbed.Live = relationship.m_Children;
                        relationship.m_Children.RemoveAll(isRuntimeOwned);
                    }
                }

                // Serialize all present components. The SAVE_COMPONENT(...) enumeration
                // is generated by OloHeaderTool from every `struct *Component` with a
                // save serializer (see SaveGameComponentSerializer.cpp) — DO NOT hand-
                // edit. Add a Serialize() overload + REGISTER_SAVE_COMPONENT and the
                // next GenerateBindings run adds the component here automatically.
                // Guarded by SaveGameComponentSerializerCoverageTest.
#include "OloEngine/SaveGame/Generated/SaveGameComponentCapture.Generated.inl"

                // The active native game module's components (issue #1731), in the
                // same `typeHash, size, blob` framing SAVE_COMPONENT writes. A
                // component the module excluded from save-games (with a stated
                // reason, GameModuleRegistry::ExcludeFromSaveGames) has no
                // serializer and is skipped here on purpose.
                const u32 activeModuleNameHash = Hash::GenerateFNVHash(GameModuleHost::GetActiveName());
                for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
                {
                    void* component = info.SerializeSaveGame ? info.TryGet(entity) : nullptr;
                    if (!component)
                        continue;
                    std::vector<u8> compBuf;
                    {
                        FMemoryWriter cw(compBuf);
                        cw.ArIsSaveGame = true;
                        info.SerializeSaveGame(cw, component);
                        if (cw.IsError())
                        {
                            OLO_CORE_ERROR("[SaveGameSerializer] The game module's serializer for {} failed", info.Name);
                            writer.SetError();
                            break;
                        }
                    }
                    const u64 blockBytes = 2 * sizeof(u32) + compBuf.size();
                    if (blockBytes > kMaxComponentBlockBytes)
                    {
                        ReportOversizedBlock(std::string("The game module component ") + info.Name, uuid, blockBytes);
                        writer.SetError();
                        break;
                    }
                    u32 hashToWrite = kGameModuleBlockHash;
                    u32 moduleNameHash = activeModuleNameHash;
                    u32 componentHash = info.SaveGameHash;
                    u32 dataSize = static_cast<u32>(blockBytes);
                    writer << hashToWrite << dataSize << moduleNameHash << componentHash;
                    if (!compBuf.empty())
                        writer.Serialize(compBuf.data(), static_cast<i64>(compBuf.size()));
                }
                if (writer.IsError())
                    break;
            }

            // ISaveable blob for ScriptComponent custom state
            if (entity.HasComponent<ScriptComponent>())
            {
                const auto& sc = entity.GetComponent<ScriptComponent>();
                std::vector<u8> saveableBlob;
                if (!CollectSaveableData(uuid, sc.ClassName, saveableBlob))
                {
                    OLO_CORE_ERROR("[SaveGameSerializer] CollectSaveableData failed for entity {}", static_cast<u64>(uuid));
                    writer.SetError();
                    break;
                }
                if (saveableBlob.size() > kMaxComponentBlockBytes)
                {
                    ReportOversizedBlock("The ISaveable state of script " + sc.ClassName, uuid, saveableBlob.size());
                    writer.SetError();
                    break;
                }
                if (!saveableBlob.empty())
                {
                    u32 saveableHash = kSaveableTypeHash;
                    u32 dataSize = static_cast<u32>(saveableBlob.size());
                    writer << saveableHash << dataSize;
                    writer.Serialize(saveableBlob.data(), static_cast<i64>(dataSize));
                }
            }

            // End-of-entity sentinel
            u32 endMarker = kEndOfEntityMarker;
            writer << endMarker;
        }

        // Restore original initial velocities for 3D rigidbodies
        for (auto const& backup : rb3dBackups)
        {
            auto& rb3d = scene.m_Registry.get<Rigidbody3DComponent>(backup.Entity);
            rb3d.m_InitialLinearVelocity = backup.LinearVelocity;
            rb3d.m_InitialAngularVelocity = backup.AngularVelocity;
        }

        // If serialization failed, return empty buffer so callers detect the error
        if (writer.IsError())
        {
            return {};
        }

        return buffer;
    }

    // ========================================================================
    // RestoreSceneState
    // ========================================================================

    // Deserialize entities into a staging scene. Returns whether parsing succeeded.
    // Deferred ISaveable restore entry — collected during staging, applied post-commit.
    struct DeferredSaveableEntry
    {
        UUID EntityID;
        std::string ClassName;
        std::vector<u8> Data;
    };

    static std::string_view MeshImportPath(Entity entity)
    {
        return entity.HasComponent<AnimationStateComponent>() ? std::string_view(entity.GetComponent<AnimationStateComponent>().m_SourceFilePath) : std::string_view{};
    }

    // A bind-pose-only import made before #1715 has no saved source path.
    // Its UUID and the authored clipless rig are its surviving identity.
    static bool IsLegacyBindPose(Entity saved, Entity authored)
    {
        return !saved.HasComponent<AnimationStateComponent>() &&
               saved.HasComponent<SkeletonComponent>() && authored.HasComponent<SkeletonComponent>() &&
               authored.GetComponent<SkeletonComponent>().m_Skeleton &&
               (!authored.HasComponent<AnimationStateComponent>() ||
                authored.GetComponent<AnimationStateComponent>().m_AvailableClips.empty());
    }

    static bool SameMaterialOwner(Entity saved, Entity authored)
    {
        if (saved.HasComponent<ModelComponent>() != authored.HasComponent<ModelComponent>() ||
            saved.HasComponent<MeshComponent>() != authored.HasComponent<MeshComponent>())
            return false;
        if (saved.HasComponent<ModelComponent>() &&
            !FileSystem::SameSourcePath(saved.GetComponent<ModelComponent>().m_FilePath, authored.GetComponent<ModelComponent>().m_FilePath))
            return false;
        if (saved.HasComponent<MeshComponent>() &&
            saved.GetComponent<MeshComponent>().m_Primitive != authored.GetComponent<MeshComponent>().m_Primitive)
            return false;
        return FileSystem::SameSourcePath(MeshImportPath(saved), MeshImportPath(authored)) || IsLegacyBindPose(saved, authored);
    }

    static bool DeserializeEntitiesInto(Scene& staging, const Scene& authoredScene, FMemoryReader& reader,
                                        std::vector<DeferredSaveableEntry>& outDeferredSaveables)
    {
        OLO_PROFILE_FUNCTION();

        u32 entityCount = 0;
        reader << entityCount;
        if (reader.IsError())
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Failed to read entity count");
            return false;
        }

        if (static constexpr u32 kMaxEntityCount = 1'000'000; entityCount > kMaxEntityCount)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Entity count {} exceeds maximum {}", entityCount, kMaxEntityCount);
            return false;
        }

        for (u32 i = 0; i < entityCount; ++i)
        {
            UUID uuid;
            reader << uuid;
            if (reader.IsError())
            {
                OLO_CORE_ERROR("[SaveGameSerializer] Failed to read UUID for entity {}", i);
                return false;
            }

            // Create entity with the saved UUID
            Entity entity = staging.CreateEntityWithUUID(uuid, "");

            bool loadFailed = false;
            std::optional<std::vector<u8>> materialData;
            constexpr u32 materialType = Hash::GenerateFNVHash("MaterialComponent");

            // Read component blocks until end-of-entity sentinel (typeHash == 0)
            while (true)
            {
                if (reader.AtEnd() || reader.IsError())
                {
                    OLO_CORE_ERROR("[SaveGameSerializer] Unexpected end of data at entity {} (missing end marker)", i);
                    return false;
                }

                u32 typeHash = 0;
                reader << typeHash;

                // End-of-entity sentinel
                if (typeHash == kEndOfEntityMarker)
                {
                    break;
                }

                u32 dataSize = 0;
                reader << dataSize;

                // Sanity limit
                if (reader.IsError() || dataSize > SaveGameSerializer::kMaxComponentBlockBytes)
                {
                    OLO_CORE_ERROR("[SaveGameSerializer] Corrupt component block at entity {}", i);
                    return false;
                }

                // Read component data blob
                std::vector<u8> compData(dataSize);
                if (dataSize > 0)
                {
                    reader.Serialize(compData.data(), static_cast<i64>(dataSize));
                }

                if (reader.IsError())
                {
                    OLO_CORE_ERROR("[SaveGameSerializer] Read error at entity {}", i);
                    return false;
                }

                // The save carries material factors. Read them over the authored maps,
                // shader and alpha settings after this entity's source identity
                // is known, independent of the order of its component blocks.
                if (typeHash == materialType)
                {
                    if (materialData)
                        return false;
                    materialData.emplace(std::move(compData));
                    continue;
                }

                // Match typeHash to component and deserialize
                bool matched = false;

#define TRY_LOAD_COMPONENT(ComponentType) \
    if (!matched)                         \
    LOAD_COMPONENT(ComponentType, entity, typeHash, compData)

                // The TRY_LOAD_COMPONENT(...) restore matcher is generated by
                // OloHeaderTool — the exact complement of the SAVE_COMPONENT capture
                // list above, so a captured component is always restorable. DO NOT
                // hand-edit; see SaveGameComponentSerializer.cpp. Order is irrelevant
                // (each stream block is matched by typeHash), so unlike the former
                // hand list IDComponent is just another TRY_LOAD_COMPONENT entry.
#include "OloEngine/SaveGame/Generated/SaveGameComponentRestore.Generated.inl"

#undef TRY_LOAD_COMPONENT

                // A block of a native game module (issue #1731), restored through
                // the serializer the active module registered. Mirrors
                // LOAD_COMPONENT. Unlike an unknown engine type, a module block the
                // active module cannot restore fails the load: the checkpoint would
                // otherwise come back without that game state and report success
                // (a save copied into a project without the module, or a module
                // that dropped the component).
                if (!matched && typeHash == kGameModuleBlockHash)
                {
                    matched = true;
                    u32 moduleNameHash = 0;
                    u32 componentHash = 0;
                    const bool framed = compData.size() >= 2 * sizeof(u32);
                    if (framed)
                    {
                        std::memcpy(&moduleNameHash, compData.data(), sizeof(u32));
                        std::memcpy(&componentHash, compData.data() + sizeof(u32), sizeof(u32));
                    }
                    const GameModuleRegistry* gameModule = GameModuleHost::GetActive();
                    const bool sameModule = gameModule && Hash::GenerateFNVHash(gameModule->GetModuleName()) == moduleNameHash;
                    const GameComponentInfo* info = sameModule ? gameModule->FindComponentBySaveGameHash(componentHash) : nullptr;
                    if (!framed || !info || !info->SerializeSaveGame)
                    {
                        OLO_CORE_ERROR("[SaveGameSerializer] The save holds a component of a native game module (module hash "
                                       "{:#010x}, component hash {:#010x}) that {} cannot restore; the load was refused "
                                       "rather than dropping or misreading that game state",
                                       moduleNameHash, componentHash,
                                       gameModule ? "the active game module '" + gameModule->GetModuleName() + "'"
                                                  : std::string("this project (no game module is active)"));
                        loadFailed = true;
                        continue;
                    }
                    const std::vector<u8> body(compData.begin() + 2 * sizeof(u32), compData.end());
                    const bool wasAdded = !info->Has(entity);
                    void* component = info->AddDefault(entity);
                    FMemoryReader cr(body);
                    cr.ArIsSaveGame = true;
                    info->SerializeSaveGame(cr, component);
                    if (cr.IsError() || cr.Tell() != static_cast<i64>(body.size()))
                    {
                        OLO_CORE_WARN("[SaveGameSerializer] Incomplete deserialization of {} ({}/{} bytes)", info->Name,
                                      cr.Tell(), body.size());
                        if (wasAdded)
                            info->Remove(entity);
                        loadFailed = true;
                    }
                }

                // ISaveable blob: defer restore until after staging is committed
                if (!matched && typeHash == kSaveableTypeHash)
                {
                    if (entity.HasComponent<ScriptComponent>())
                    {
                        outDeferredSaveables.push_back({ uuid, entity.GetComponent<ScriptComponent>().ClassName, compData });
                    }
                    matched = true;
                }

                // Unknown component types are silently skipped (forward compatible)
            }

            if (materialData)
            {
                if (const auto authored = authoredScene.TryGetEntityWithUUID(uuid);
                    authored && authored->HasComponent<MaterialComponent>() && SameMaterialOwner(entity, *authored))
                    entity.AddComponent<MaterialComponent>(authored->GetComponent<MaterialComponent>());
                [[maybe_unused]] bool matched = false;
                LOAD_COMPONENT(MaterialComponent, entity, materialType, *materialData)
            }

            if (loadFailed)
            {
                OLO_CORE_ERROR("[SaveGameSerializer] Component deserialization failed for entity {} (UUID {})", i, static_cast<u64>(uuid));
                return false;
            }
        }

        return !reader.IsError();
    }

    static f32 RestoredClipTime(const AnimationStateComponent& state)
    {
        const f32 duration = state.m_CurrentClip ? state.m_CurrentClip->Duration : 0.0f;
        if (!std::isfinite(state.m_CurrentTime) || !std::isfinite(duration) || duration <= 0.0f)
            return 0.0f;
        if (!state.m_Loop)
            return std::clamp(state.m_CurrentTime, 0.0f, duration);
        const f32 time = std::fmod(state.m_CurrentTime, duration);
        return time < 0.0f ? time + duration : time;
    }

    static void RestoreImportedPose(Entity saved, Entity authored)
    {
        AnimationStateComponent sample;
        if (saved.HasComponent<AnimationStateComponent>() && authored.HasComponent<AnimationStateComponent>())
        {
            auto& state = saved.GetComponent<AnimationStateComponent>();
            ModelImporter::BindAnimationClips(state, authored.GetComponent<AnimationStateComponent>().m_AvailableClips);
            // ApplyClipRequest sets the selected index to the destination as
            // soon as a blend starts. The save omits the outgoing clip identity.
            if (state.m_Blending)
            {
                state.m_CurrentTime = state.m_NextTime;
                state.m_Loop = state.m_NextLoop;
            }
            state.m_Blending = false;
            state.m_BlendTime = state.m_BlendFactor = state.m_NextTime = 0.0f;
            state.m_CurrentTime = RestoredClipTime(state);
            if (!std::isfinite(state.m_BlendDuration) || state.m_BlendDuration < 0.001f)
                state.m_BlendDuration = 0.001f;

            // Evaluate the first frame even when paused. Keep queued requests
            // and root-motion deltas out of this zero-time pose evaluation.
            sample.m_CurrentClip = state.m_CurrentClip;
            sample.m_CurrentTime = state.m_CurrentTime;
            sample.m_Loop = state.m_Loop;
            sample.m_RootMotion = state.m_RootMotion;
        }
        if (!saved.HasComponent<SkeletonComponent>() || !authored.HasComponent<SkeletonComponent>())
            return;
        const auto& source = authored.GetComponent<SkeletonComponent>().m_Skeleton;
        if (!source)
            return;

        // Each actor owns its mutable pose and velocity history. Never carry
        // the old registry's bone-entity lookup cache into the staged scene.
        auto skeleton = Ref<Skeleton>::Create();
        static_cast<SkeletonData&>(*skeleton) = static_cast<const SkeletonData&>(*source);
        Animation::AnimationSystem::Update(sample, *skeleton, 0.0f);
        skeleton->ResetBoneHistory();
        saved.GetComponent<SkeletonComponent>().SetSkeleton(skeleton);
    }

    // Calls function(target, source, saved, original) for every restored component
    // whose entity has the same component in the scene the save is loaded over.
    template<class ComponentType, class Function>
    static void ForEachAuthoredComponent(Scene& staging, Scene& authored, const Function& function)
    {
        for (auto [handle, id, target] : staging.GetAllEntitiesWith<IDComponent, ComponentType>().each())
        {
            if (const auto original = authored.TryGetEntityWithUUID(id.ID); original && original->template HasComponent<ComponentType>())
                function(target, std::as_const(original->template GetComponent<ComponentType>()), Entity{ handle, &staging }, *original);
        }
    }

    template<class ComponentType, class... MemberTypes>
    static void RestoreAuthoredFields(Scene& staging, Scene& authored, MemberTypes ComponentType::*... members)
    {
        ForEachAuthoredComponent<ComponentType>(staging, authored, [members...](ComponentType& target, const ComponentType& source, Entity, Entity)
                                                { ((target.*members = source.*members), ...); });
    }

    // The authored state the component payloads leave out. A field the save does
    // not carry must be listed here, or it stands at its default after a load:
    // AuthoredFieldsSaveLoadTest fills every field a scene file holds and fails on
    // one that does not come back (#2193).
    static void RestoreAuthoredState(Scene& staging, Scene& scene)
    {
        // The decal mode selects which of its bindings is sampled.
        RestoreAuthoredFields(staging, scene, &SpriteRendererComponent::Texture);
        RestoreAuthoredFields(staging, scene, &UIImageComponent::m_Texture);
        RestoreAuthoredFields(staging, scene, &UIPanelComponent::m_BackgroundTexture);
        RestoreAuthoredFields(staging, scene, &DecalComponent::m_AlbedoTexture, &DecalComponent::m_NormalTexture,
                              &DecalComponent::m_RMATexture, &DecalComponent::m_EmissiveTexture, &DecalComponent::m_Mode);
        RestoreAuthoredFields(staging, scene, &TextComponent::FontAsset, &TextComponent::MaxWidth, &TextComponent::DropShadow,
                              &TextComponent::ShadowDistance, &TextComponent::ShadowColor);
        RestoreAuthoredFields(staging, scene, &UITextComponent::m_FontAsset);
        RestoreAuthoredFields(staging, scene, &UIInputFieldComponent::m_FontAsset);
        RestoreAuthoredFields(staging, scene, &UIDropdownComponent::m_FontAsset);
        RestoreAuthoredFields(staging, scene, &CameraComponent::RuntimeControl, &CameraComponent::FlySpeed);
        RestoreAuthoredFields(staging, scene, &TileRendererComponent::TileMesh);

        // Which components of a prefab instance differ from the prefab. The save has its ids.
        ForEachAuthoredComponent<PrefabComponent>(staging, scene, [](PrefabComponent& target, const PrefabComponent& source, Entity, Entity)
                                                  {
            if (static_cast<u64>(target.m_PrefabID) == static_cast<u64>(source.m_PrefabID) &&
                static_cast<u64>(target.m_PrefabEntityID) == static_cast<u64>(source.m_PrefabEntityID))
                target = source; });

        // The clip and the event a source plays. The save has its playback settings.
        ForEachAuthoredComponent<AudioSourceComponent>(staging, scene, [](AudioSourceComponent& target, const AudioSourceComponent& source, Entity, Entity)
                                                       {
            target.Source = source.Source;
            target.SetUseEventSystem(source.GetUseEventSystem());
            target.SetStartEvent(source.GetStartEvent());
            target.SetStartCommandID(source.GetStartCommandID()); });

        // What a particle system draws, how many it holds and the systems its
        // sub-emitters feed. The settings are authored, the particles in flight
        // belong to the world being replaced.
        ForEachAuthoredComponent<ParticleSystemComponent>(staging, scene, [](ParticleSystemComponent& target, const ParticleSystemComponent& source, Entity, Entity)
                                                          {
            target.System.SetMaxParticles(source.System.GetMaxParticles());
            target.Texture = source.Texture;
            target.ParticleMesh = source.ParticleMesh;
            target.ChildSystems = source.ChildSystems;
            target.ChildTextures = source.ChildTextures;
            for (auto& child : target.ChildSystems)
            {
                const bool playing = child.Playing;
                child.Reset();
                child.Playing = playing;
                child.SetJoltScene(nullptr); // the replaced world's; Scene sets it again
            } });

        // The built map, while the save still names the source it was built from.
        // One assigned without a file has no other way back.
        ForEachAuthoredComponent<EnvironmentMapComponent>(staging, scene, [](EnvironmentMapComponent& target, const EnvironmentMapComponent& source, Entity, Entity)
                                                          {
            if (static_cast<u64>(target.m_EnvironmentMapAsset) == static_cast<u64>(source.m_EnvironmentMapAsset) &&
                target.m_FilePath == source.m_FilePath && target.m_IsCubemapFolder == source.m_IsCubemapFolder &&
                target.m_UseSphericalHarmonics == source.m_UseSphericalHarmonics)
                target.m_EnvironmentMap = source.m_EnvironmentMap; });

        // A generated LOD chain is not in the save (its levels are memory-only
        // meshes). The scene load generated one for the same geometry. The
        // commit hands over their ownership (RestoreOrValidate).
        ForEachAuthoredComponent<LODGroupComponent>(staging, scene, [](LODGroupComponent& target, const LODGroupComponent& source, Entity saved, Entity original)
                                                    {
            const auto geometry = [](Entity entity)
            { return entity.HasComponent<MeshComponent>() ? entity.GetComponent<MeshComponent>().m_MeshSource : Ref<MeshSource>{}; };
            if (target.m_AutoGenerated && source.m_AutoGenerated && geometry(saved) == geometry(original))
            {
                target.m_LODGroup.Levels = source.m_LODGroup.Levels;
                target.m_GeneratedLODHandles = source.m_GeneratedLODHandles;
            } });

        // What the ground is painted with. The save has no layers, and without them the terrain
        // draws the built-in grass: a winter resort came back green (#2163).
        ForEachAuthoredComponent<TerrainComponent>(staging, scene, [](TerrainComponent& target, const TerrainComponent& source, Entity, Entity)
                                                   { target.TakeMaterialOf(source); });
    }

    SaveGameRestoreResult SaveGameSerializer::Restore(Scene& scene, const std::vector<u8>& data)
    {
        return RestoreOrValidate(scene, data, true);
    }

    SaveGameRestoreResult SaveGameSerializer::Validate(Scene& scene, const std::vector<u8>& data)
    {
        return RestoreOrValidate(scene, data, false);
    }

    SaveGameRestoreResult SaveGameSerializer::RestoreOrValidate(Scene& scene, const std::vector<u8>& data, bool commit)
    {
        OLO_PROFILE_FUNCTION();

        if (scene.m_BlockCheckpointLoad)
        {
            OLO_CORE_WARN("[SaveGameSerializer] Cannot load a checkpoint during teardown or another checkpoint commit");
            return SaveGameRestoreResult::Busy;
        }
        if (data.empty())
        {
            return SaveGameRestoreResult::Refused;
        }

        FMemoryReader reader(data);
        reader.ArIsSaveGame = true;

        u32 settingsMarker = 0;
        reader << settingsMarker;

        // The module header (#1755). Another module, no module, or another save
        // version is refused here, before anything else is read.
        std::optional<SavedGameModuleHeader> savedModule;
        if (settingsMarker == kGameModuleMarker)
        {
            savedModule.emplace();
            if (!ReadSettingsBlock(reader, "GameModule", [&savedModule](FArchive& ar)
                                   { SerializeGameModuleHeader(ar, *savedModule); }))
                return SaveGameRestoreResult::Refused;
            reader << settingsMarker;
        }
        if (const auto* module = GameModuleHost::GetActive())
        {
            if (!savedModule || savedModule->ModuleName.ToView() != std::string_view(module->GetModuleName()))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] This save was made {}, not by the active game module '{}'. The scene is unchanged.",
                               savedModule ? "by game module '" + savedModule->ModuleName.ToStdString() + "'" : std::string("without a game module"),
                               module->GetModuleName());
                return SaveGameRestoreResult::IncompatibleModuleVersion;
            }
            if (!module->LoadsSaveVersion(savedModule->SaveVersion))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] This save is {} save version {}; this build loads only version {}. "
                               "The scene is unchanged.",
                               module->GetModuleName(), savedModule->SaveVersion, module->DescribeLoadedSaveVersions());
                return SaveGameRestoreResult::IncompatibleModuleVersion;
            }
            if (savedModule->Digest.has_value() != static_cast<bool>(module->GetStateDigest()))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] The save {} a state digest, but the active game module {} one. The scene is unchanged.",
                               savedModule->Digest ? "carries" : "lacks", module->GetStateDigest() ? "defines" : "defines no");
                return SaveGameRestoreResult::Refused;
            }
        }
        else if (savedModule)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] This save was made by game module '{}', and no game module is active. The scene is unchanged.",
                           savedModule->ModuleName.ToView());
            return SaveGameRestoreResult::IncompatibleModuleVersion;
        }

        Ref<GameContentState> restoredContent;
        if (const auto* module = GameModuleHost::GetActive(); module && !module->GetContentTypes().empty())
        {
            FString savedFingerprint;
            if (settingsMarker != kGameContentMarker ||
                !ReadSettingsBlock(reader, "GameContent", [&savedFingerprint](FArchive& ar)
                                   { ar << savedFingerprint; }))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] This checkpoint has no valid game content fingerprint. Re-save with this build.");
                return SaveGameRestoreResult::Refused;
            }
            restoredContent = GameModuleHost::GetActiveContent();
            const bool same = restoredContent->Database && savedFingerprint.ToView() == restoredContent->Database->GetFingerprint().ToString();
            if (!same && restoredContent->Database && std::ranges::contains(module->GetLoadedContent(), savedFingerprint.ToView()))
            {
                OLO_CORE_WARN("[SaveGameSerializer] This save was made with the older game content {}. It goes on with today's, {}.",
                              savedFingerprint.ToView(), restoredContent->Database->GetFingerprint().ToString());
            }
            else if (!same)
            {
                OLO_CORE_ERROR("[SaveGameSerializer] Checkpoint content {} is unavailable in this project. Restore matching definitions to continue.",
                               savedFingerprint.ToView());
                return SaveGameRestoreResult::Refused;
            }
            reader << settingsMarker;
        }

        // --- Parse settings into local temporaries ---
        if (settingsMarker != 0x53455453)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Invalid settings marker");
            return SaveGameRestoreResult::Refused;
        }

        // SEEDED FROM THE LIVE SCENE, not default-constructed. Every one of
        // these is overwritten field by field by the reads below — except any
        // field this archive predates or deliberately does not carry, which
        // then retains the value the scene was loaded with. Default-
        // constructing instead would silently reset such a field to a global
        // default that has nothing to do with the scene the player is in.
        PostProcessSettings postProcess = scene.m_PostProcessSettings;
        SnowSettings snow = scene.m_SnowSettings;
        FogSettings fog = scene.m_FogSettings;
        WindSettings wind = scene.m_WindSettings;
        SnowAccumulationSettings snowAccum = scene.m_SnowAccumulationSettings;
        SnowEjectaSettings snowEjecta = scene.m_SnowEjectaSettings;
        SkinDiffusionSettings skinDiffusion = scene.m_SkinDiffusionSettings;
        PrecipitationSettings precipitation = scene.m_PrecipitationSettings;
        StreamingSettings streaming = scene.m_StreamingSettings;
        DialogueVariables dialogueVariables;
        glm::vec3 worldOrigin(0.0f);

        const bool settingsRead =
            ReadSettingsBlock(reader, "PostProcess", [&](FArchive& ar)
                              { SerializePostProcessSettings(ar, postProcess); }) &&
            ReadSettingsBlock(reader, "Snow", [&](FArchive& ar)
                              { SerializeSnowSettings(ar, snow); }) &&
            ReadSettingsBlock(reader, "Fog", [&](FArchive& ar)
                              { SerializeFogSettings(ar, fog); }) &&
            ReadSettingsBlock(reader, "Wind", [&](FArchive& ar)
                              { SerializeWindSettings(ar, wind); }) &&
            ReadSettingsBlock(reader, "SnowAccumulation", [&](FArchive& ar)
                              { SerializeSnowAccumulationSettings(ar, snowAccum); }) &&
            ReadSettingsBlock(reader, "SnowEjecta", [&](FArchive& ar)
                              { SerializeSnowEjectaSettings(ar, snowEjecta); }) &&
            ReadSettingsBlock(reader, "SkinDiffusion", [&](FArchive& ar)
                              { SerializeSkinDiffusionSettings(ar, skinDiffusion); }) &&
            ReadSettingsBlock(reader, "Precipitation", [&](FArchive& ar)
                              { SerializePrecipitationSettings(ar, precipitation); }) &&
            ReadSettingsBlock(reader, "Streaming", [&](FArchive& ar)
                              { SerializeStreamingSettings(ar, streaming); }) &&
            ReadSettingsBlock(reader, "DialogueVariables", [&](FArchive& ar)
                              { SerializeDialogueVariables(ar, dialogueVariables); }) &&
            ReadSettingsBlock(reader, "WorldOrigin", [&](FArchive& ar)
                              {
                                  ar << worldOrigin;
                                  if (!std::isfinite(worldOrigin.x) || !std::isfinite(worldOrigin.y) || !std::isfinite(worldOrigin.z))
                                      ar.SetError(); });
        if (!settingsRead)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Failed to parse scene settings, scene is unchanged");
            return SaveGameRestoreResult::Refused;
        }

        // --- Entities marker ---
        u32 entitiesMarker = 0;
        reader << entitiesMarker;
        if (entitiesMarker != 0x454E5453)
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Invalid entities marker");
            return SaveGameRestoreResult::Refused;
        }

        // --- Deserialize entities into a staging scene ---
        // If deserialization fails, the real scene is untouched.
        Ref<Scene> staging = Ref<Scene>::Create();
        staging->m_ViewportWidth = scene.m_ViewportWidth;
        staging->m_ViewportHeight = scene.m_ViewportHeight;

        std::vector<DeferredSaveableEntry> deferredSaveables;
        if (!DeserializeEntitiesInto(*staging, scene, reader, deferredSaveables))
        {
            OLO_CORE_ERROR("[SaveGameSerializer] Entity deserialization failed, scene is unchanged");
            return SaveGameRestoreResult::Refused;
        }

        if (!reader.AtEnd())
        {
            OLO_CORE_ERROR("[SaveGameSerializer] {} trailing bytes after entity data — rejecting payload",
                           reader.TotalSize() - reader.Tell());
            return SaveGameRestoreResult::Refused;
        }

        // Each tag was read straight into its component, so the name index still
        // holds every entity under the name it was created with. Built once from
        // the final tags: renaming entities one by one rescans the growing group
        // under that shared name. The digest below may look entities up by name.
        {
            auto tags = staging->m_Registry.view<TagComponent>();
            staging->m_EntityNameMap.clear();
            staging->m_EntityNameMap.reserve(tags.size());
            for (auto [handle, tag] : tags.each())
                staging->m_EntityNameMap.emplace(tag.Tag, handle);
        }

        // Continue loads the authored scene before applying the save. The save
        // carries geometry identities and gameplay flags, while the model and
        // primitive resources belong to that loaded scene. Retain matching
        // resources before destroying the old registry.
        auto models = staging->GetAllEntitiesWith<IDComponent, ModelComponent>();
        for (auto [handle, id, model] : models.each())
        {
            if (const auto original = scene.TryGetEntityWithUUID(id.ID); original && original->HasComponent<ModelComponent>())
            {
                const auto& source = original->GetComponent<ModelComponent>();
                if (!model.m_FilePath.empty() && FileSystem::SameSourcePath(model.m_FilePath, source.m_FilePath))
                {
                    model.m_Model = source.m_Model;
                }
            }
        }
        auto meshes = staging->GetAllEntitiesWith<IDComponent, MeshComponent>();
        for (auto [handle, id, mesh] : meshes.each())
        {
            if (const auto original = scene.TryGetEntityWithUUID(id.ID); original && original->HasComponent<MeshComponent>())
            {
                const auto& source = original->GetComponent<MeshComponent>();
                if (!source.m_MeshSource || mesh.m_Primitive != source.m_Primitive)
                {
                    continue;
                }

                // A saved source file is explicit identity. Never let a currently
                // registered mesh override a different (or removed) import path.
                Entity saved{ handle, staging.get() };
                const auto savedPath = MeshImportPath(saved);
                const bool legacyBindPose = IsLegacyBindPose(saved, *original);
                if (!legacyBindPose && !FileSystem::SameSourcePath(savedPath, MeshImportPath(*original)))
                {
                    continue;
                }

                // The save has no separate MeshSourceHandle field. Without an import
                // path, the scene supplies its registered mesh or matching primitive.
                const bool hasAssetHandle = static_cast<u64>(source.m_MeshSource->GetHandle()) != 0;
                if (legacyBindPose || !savedPath.empty() || hasAssetHandle || mesh.m_Primitive != MeshPrimitive::None)
                {
                    mesh.m_MeshSource = source.m_MeshSource;
                    RestoreImportedPose(saved, *original);
                }
            }
        }

        // A primitive on an entity the authored scene does not have (one spawned
        // at runtime) has no scene mesh to take: rebuild it from the primitive
        // the save carries, as a scene file does. Without this it came back
        // with no mesh and drew nothing (#1863).
        for (auto [handle, id, mesh] : meshes.each())
        {
            if (!mesh.m_MeshSource && mesh.m_Primitive != MeshPrimitive::None && MeshImportPath(Entity{ handle, staging.get() }).empty())
                mesh.m_MeshSource = SharedPrimitiveSource(mesh.m_Primitive);
        }

        // An instanced batch saves its primitive but not its mesh or override
        // material: take both from the matching authored entity, as a mesh does,
        // or rebuild a primitive batch from its primitive. Neither happened, so
        // every instanced batch came back with no mesh and drew nothing (#1863).
        auto batches = staging->GetAllEntitiesWith<IDComponent, InstancedMeshComponent>();
        for (auto [handle, id, batch] : batches.each())
        {
            if (const auto original = scene.TryGetEntityWithUUID(id.ID); original && original->HasComponent<InstancedMeshComponent>())
            {
                const auto& source = original->GetComponent<InstancedMeshComponent>();
                if (source.MeshSource && source.Primitive == batch.Primitive)
                {
                    batch.MeshSource = source.MeshSource;
                    batch.OverrideMaterial = source.OverrideMaterial;
                    continue;
                }
            }
            if (!batch.MeshSource && batch.Primitive != MeshPrimitive::None)
                batch.MeshSource = SharedPrimitiveSource(batch.Primitive);
        }

        // The component payloads carry the played state. The rest comes from the
        // matching scene entity while both registries are live, and after the
        // meshes above: a generated LOD chain follows its mesh.
        RestoreAuthoredState(*staging, scene);

        // The staged world must reproduce the digest the save recorded (#1755),
        // checked before it replaces the world in play so a mismatch changes
        // nothing.
        if (savedModule && savedModule->Digest)
        {
            // The staged world holds everything the save restores, not only its
            // entities: a digest may read the saved settings, dialogue variables,
            // world origin or pinned content. Copies: the live scene gets the
            // originals only after this check passes.
            staging->m_PostProcessSettings = postProcess;
            staging->m_SnowSettings = snow;
            staging->m_FogSettings = fog;
            staging->m_WindSettings = wind;
            staging->m_SnowAccumulationSettings = snowAccum;
            staging->m_SnowEjectaSettings = snowEjecta;
            staging->m_SkinDiffusionSettings = skinDiffusion;
            staging->m_PrecipitationSettings = precipitation;
            staging->m_StreamingSettings = streaming;
            staging->m_DialogueVariables = dialogueVariables;
            staging->m_WorldOrigin = worldOrigin;
            if (restoredContent)
                staging->GetGameState().Content = restoredContent;
            const GameStateDigest restoredDigest = GameModuleHost::GetActive()->GetStateDigest()(*staging);
            // A save of an older version that this module still reads (GameModuleRegistry::SetSaveVersion) can carry
            // the digest of an older recipe, which no world reproduces today.
            const bool olderRecipe = savedModule->SaveVersion != GameModuleHost::GetActive()->GetSaveVersion() &&
                                     (restoredDigest.Version != savedModule->Digest->Version || restoredDigest.SchemaFingerprint != savedModule->Digest->SchemaFingerprint);
            if (olderRecipe)
                OLO_CORE_WARN("[SaveGameSerializer] This save is of the older save version {}. Its state digest {} was made by another recipe "
                              "than today's, so the restored world is not compared with it.",
                              savedModule->SaveVersion, savedModule->Digest->ToString());
            else if (!(restoredDigest == *savedModule->Digest))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] The restored world does not reproduce the save's state digest (saved {}, "
                               "restored {}). The save is refused and the scene is unchanged.",
                               savedModule->Digest->ToString(), restoredDigest.ToString());
                return SaveGameRestoreResult::StateMismatch;
            }
        }

        // A validation (a load queued from inside a tick, #2001) stops here. One
        // thing after the commit can still fail: a script's ISaveable reader, which
        // runs against the live script instances and so cannot run before it
        // (PartiallyRestored).
        if (!commit)
            return SaveGameRestoreResult::Restored;

        // --- All parsing succeeded — commit to real scene ---

        // A restored LOD chain draws the generated meshes of the chain it
        // replaces. Destroying that entity below would release them, so they
        // belong to the restored one from here on.
        ForEachAuthoredComponent<LODGroupComponent>(*staging, scene, [](const LODGroupComponent& target, const LODGroupComponent&, Entity, Entity original)
                                                    {
            if (!target.m_GeneratedLODHandles.IsEmpty())
                original.GetComponent<LODGroupComponent>().m_GeneratedLODHandles.Reset(); });

        TGuardValue<bool> committing(scene.m_BlockCheckpointLoad, true);
        const bool restart = scene.StopRuntimeForCheckpoint();

        // Apply settings
        scene.m_PostProcessSettings = std::move(postProcess);
        scene.m_SnowSettings = std::move(snow);
        scene.m_FogSettings = std::move(fog);
        scene.m_WindSettings = std::move(wind);
        scene.m_SnowAccumulationSettings = std::move(snowAccum);
        scene.m_SnowEjectaSettings = std::move(snowEjecta);
        scene.m_SkinDiffusionSettings = std::move(skinDiffusion);
        scene.m_PrecipitationSettings = std::move(precipitation);
        scene.m_StreamingSettings = std::move(streaming);

        // Destroy all existing entities in the real scene (children before parents)
        {
            auto allEntities = scene.GetAllEntitiesWith<IDComponent>();
            std::vector<Entity> toDestroy;
            for (auto e : allEntities)
            {
                toDestroy.emplace_back(e, &scene);
            }

            auto getDepth = [](Entity& ent) -> u32
            {
                u32 depth = 0;
                Entity current = ent;
                while (current.GetParentUUID() != UUID(0))
                {
                    ++depth;
                    current = current.GetParent();
                    if (!current)
                    {
                        break;
                    }
                }
                return depth;
            };

            std::ranges::sort(toDestroy,
                              [&getDepth](Entity& a, Entity& b)
                              {
                                  return getDepth(a) > getDepth(b);
                              });

            for (const auto& entity : toDestroy)
            {
                scene.DestroyEntity(entity);
            }
        }

        // Swap ECS registry and both entity indexes from staging into the real scene.
        // After this swap the registries are owned by the correct Scene objects.
        // NOTE: Any Entity wrappers created during DeserializeEntitiesInto pointed
        // at the staging Scene, but those are temporaries local to that call and
        // are not cached.  Callers must NOT hold Entity objects across a
        // RestoreSceneState call — the swap invalidates them.
        if (!scene.IsRunning())
        {
            for (auto [entity, id, animation] : staging->m_Registry.view<IDComponent, AnimationStateComponent>().each())
                animation.m_RestoredPlaybackOwner = static_cast<u64>(id.ID);
        }
        std::swap(scene.m_Registry, staging->m_Registry);
        std::swap(scene.m_EntityMap, staging->m_EntityMap);
        std::swap(scene.m_EntityNameMap, staging->m_EntityNameMap);
        // A Vulkan table is published as a complete version. Give the
        // replacement world its own instance storage at the next extraction,
        // even if the Scene object itself survives Quick Load (#2041).
        if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan)
            scene.m_GPUSceneOwnerToken = staging->m_GPUSceneOwnerToken;
        scene.m_WorldOrigin = worldOrigin;
        scene.GetUIData().Clear();
        // The restored texts are in the language the save was made in. The next
        // localization tick writes them in the active one, as it does for a
        // freshly added LocalizedTextComponent.
        scene.m_LocalizationGeneration = std::numeric_limits<u64>::max();

        // The native game module's per-scene state belongs to the world just
        // replaced (issue #1731): a command queued against it must not be applied
        // to the restored one, and a published view must not show its rows until the
        // module publishes again. Emptied, not destroyed: a module command's apply
        // may be what called this, from inside the queue's own ApplyPending.
        if (scene.m_GameState)
        {
            scene.m_GameState->Commands.DiscardForReplacedWorld();
            scene.m_GameState->Views.Clear();
        }
        // So does the snow the module published (#2165). Its next frame publishes the
        // restored world's; kept, the old map could pass for it.
        scene.SetSnowSurface(nullptr);
        if (restoredContent || scene.m_GameState)
            scene.GetGameState().Content = std::move(restoredContent);

        // World matrices are derived and do not travel in the checkpoint.
        // Publish the restored hierarchy before restore callbacks or the next
        // live script update can mistake a parented entity's local pose for world.
        scene.PropagateWorldTransforms();

        // After the teardown above, whose script OnDestroy callbacks may still
        // write variables, and after StopRuntimeForCheckpoint's OnRuntimeStop,
        // which clears them.
        scene.m_DialogueVariables = std::move(dialogueVariables);

        if (const auto* module = GameModuleHost::GetActive())
            module->RestorePresentation(scene);

        // Apply deferred ISaveable restores now that entities live in the committed scene
        bool restored = true;
        for (auto& entry : deferredSaveables)
        {
            if (!RestoreSaveableData(entry.EntityID, entry.ClassName, entry.Data))
            {
                OLO_CORE_ERROR("[SaveGameSerializer] ISaveable restore failed for entity {} post-commit", static_cast<u64>(entry.EntityID));
                restored = false;
                break;
            }
        }

        if (restart)
        {
            // The replacement registry is live. Its startup callbacks may load the next checkpoint.
            TGuardValue<bool> committed(scene.m_BlockCheckpointLoad, false);
            scene.OnRuntimeStart();
        }
        return restored ? SaveGameRestoreResult::Restored : SaveGameRestoreResult::PartiallyRestored;
    }

    bool SaveGameSerializer::RestoreSceneState(Scene& scene, const std::vector<u8>& data)
    {
        return Restore(scene, data) == SaveGameRestoreResult::Restored;
    }

#undef SAVE_COMPONENT
#undef LOAD_COMPONENT

} // namespace OloEngine
