#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Serialization/Archive.h"

#include <string>
#include <utility>

namespace OloEngine
{
    // ========================================================================
    // Save Slot Type
    // ========================================================================

    enum class SaveSlotType : u8
    {
        Manual = 0,
        QuickSave,
        AutoSave
    };

    // ========================================================================
    // Save Game Metadata (variable-length, human-readable info)
    // ========================================================================

    struct SaveGameMetadata
    {
        std::string DisplayName;
        std::string SceneName;
        i64 TimestampUTC = 0; // Unix timestamp (seconds since epoch)
        f32 PlaytimeSeconds = 0.0f;
        SaveSlotType SlotType = SaveSlotType::Manual;
        u32 EntityCount = 0;
        bool ThumbnailAvailable = false;

        friend FArchive& operator<<(FArchive& ar, SaveGameMetadata& meta)
        {
            ar << meta.DisplayName;
            ar << meta.SceneName;
            ar << meta.TimestampUTC;
            ar << meta.PlaytimeSeconds;
            ar << meta.SlotType;
            ar << meta.EntityCount;
            ar << meta.ThumbnailAvailable;
            return ar;
        }
    };

    // ========================================================================
    // Save Game Header (fixed 128 bytes at file start)
    // ========================================================================

    static constexpr u32 kSaveGameMagic = 0x4F4C4F53; // "OLOS" in little-endian
    // The one format version this build reads and writes. A save with any other
    // FormatVersion is rejected at the header with a message to re-save it; there
    // are no migrations and no per-field version gates (docs/agent-rules/
    // binary-format-versioning.md, #1498). Bump it when the payload layout
    // changes, once per PR. The history of past layouts is in git.
    // 47: per-coat wetness authoring and state (#1615).
    // 48: NavAgentComponent root-motion locomotion and turn speed (#1559).
    // 49: FoliageLayer::DecorrelatedVariation removed (#1502).
    // 50: SkinDiffusionSettings settings block after SnowEjecta (#1689).
    // 51: runtime-owned entities (the dialogue UI) are no longer captured;
    //     DialogueStateComponent, DialogueComponent::m_HasTriggered and the
    //     dialogue variables are (#1712). A v50 save can carry a duplicated
    //     dialogue UI hierarchy, so it is refused like every other version.
    // 52: no layout change. A save captures each terrain's height source
    //     (path, procedural recipe, shaping, auto-material rules) and each
    //     foliage layer. A v51 save of Drift carries the six islands as the
    //     procedural terrains they were; restored onto the generated islands
    //     (#1721) it would turn them back, under landmarks sited on the new
    //     ground. Refused like every other version.
    // 53: inline placements preserve their authored tint, picking ID and custom value.
    // 54: material and tile-material records omit the closure selector.
    // 55: SubmeshComponent removed (#1933).
    // 56: save the world origin and the pinned module content fingerprint (#1982, #1984).
    // 57: the header and the payload record the active game module, its save
    //     version and the world's content; the payload carries the module's
    //     state digest (#1755).
    // v58 (#1929): authored runtime UI bindings, styles and tooltips.
    // v59: UI shapes, vector icons and segmented bars (#2078).
    // v60 (#2086): CrowdAnimationComponent::m_ShadowCascadeMask.
    // v61 (#2166): TerrainLayerRule::SlopeNoiseDeg.
    // v62 (#2166): FoliageLayer::CoverRadius.
    // v65 (#2215): the directional light's texel normal bias and first cascade (63 and 64 belong to open branches).
    // v66 (#2204, #2095): FoliageLayer::LodSolidFade; UI outlines, painted lines, wrapped text
    //     and counted icons. An older save would also bring back the precipitation lens
    //     effects its scene now turns off.
    // v67 (#2166): FoliageLayer::FaceDownhill and FollowsForest.
    // v68 (#2193): the quest journal's item counts, stats, player class and
    //     faction, LocalizedTextComponent and AudioSoundGraphComponent.
    // v70 (#2092, #2093): FoliageLayer middle mesh, tree kinds, forest edge width and least height on the screen.
    // v71 (#2190): the sky computed from the air: ProceduralSkyComponent's sun
    //      strength, ground and altitude instead of an exposure, no
    //      TimeOfDayComponent::m_SkyExposureDay, WeatherPreset::Haze; and the
    //      weather director's blend, so a transition goes on where it was.
    static constexpr u32 kSaveGameFormatVersion = 71;
    static constexpr u32 kSaveGameHeaderSize = 128;

    // Compression flags (stored in Header.Flags)
    enum class SaveGameCompression : u32
    {
        None = 0,
        Zlib = 1
    };

#pragma pack(push, 1)
    struct SaveGameHeader
    {
        // u32 block (32 bytes)
        u32 Magic = kSaveGameMagic;
        u32 FormatVersion = kSaveGameFormatVersion;
        u32 EngineVersion = 1; // Bump with breaking engine changes
        u32 Flags = 0;         // SaveGameCompression bits
        u32 ChecksumCRC32 = 0; // CRC32 over everything after the header
        u32 EntityCount = 0;
        // The game module that wrote the save (FNV-1a of its name; 0: none) and
        // its save version (GameModuleRegistry::SetSaveVersion), so a load list
        // can tell an incompatible save without reading the payload (#1755).
        u32 GameModuleHash = 0;
        u32 GameModuleSaveVersion = 0;

        // u64 block (64 bytes)
        u64 MetadataOffset = 0;
        u64 MetadataSize = 0;
        u64 ThumbnailOffset = 0;
        u64 ThumbnailSize = 0;
        u64 PayloadOffset = 0;
        u64 PayloadSize = 0;             // Compressed size on disk
        u64 PayloadUncompressedSize = 0; // Original size before compression
        // FNV-1a 64 of the content fingerprint the world was pinned to (0: none),
        // so a save whose content the project lacks is known from its header too.
        u64 GameContentHash = 0;

        u8 Reserved[128 - 96] = {}; // Padding to exactly 128 bytes

        // A save is readable only if it carries the right magic and exactly the
        // current FormatVersion. Any other version, older or newer, is rejected.
        [[nodiscard]] bool IsValid() const
        {
            return Magic == kSaveGameMagic && FormatVersion == kSaveGameFormatVersion;
        }

        // Check whether the save was produced by a compatible engine version
        [[nodiscard]] bool IsCompatible() const
        {
            return IsValid() && EngineVersion == 1;
        }

        [[nodiscard]] SaveGameCompression GetCompression() const
        {
            return static_cast<SaveGameCompression>(Flags & 0xFF);
        }

        void SetCompression(SaveGameCompression compression)
        {
            Flags = (Flags & ~0xFFu) | std::to_underlying(compression);
        }
    };
#pragma pack(pop)

    static_assert(sizeof(SaveGameHeader) == kSaveGameHeaderSize, "SaveGameHeader must be exactly 128 bytes");

} // namespace OloEngine
