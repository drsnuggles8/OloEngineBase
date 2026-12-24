#pragma once

#include "OloEngine/Core/Base.h"

#include <type_traits>

namespace OloEngine
{
    // ============================================================================
    // .scenebin — Binary Scene Sidecar Cache  (issue #525)
    //
    // The wire-format version is OSceneFormat::CurrentVersion below, which
    // carries its own per-bump changelog. Deliberately NOT restated here: this
    // banner said "Version 1" through the v2 bump (#723) and the v3 one (#897),
    // because a number copied into prose has no reason to be updated with the
    // constant it duplicates.
    //
    // A derived, disposable cache written next to a scene's `.olo`/`.yaml` source
    // (`<scene>.scenebin`). YAML stays the source of truth; the sidecar exists
    // only to skip yaml-cpp's per-entity node traversal on subsequent loads, the
    // dominant cost for entity-heavy scenes (100k transform-only entities: ~43 s
    // just to tokenize + ~55 s to node-walk/convert, vs ~1 s from binary — see
    // #525 / #584).
    //
    // HYBRID coverage. Every component loads correctly through the sidecar; the
    // format is per-entity, and each entity is stored in one of two kinds:
    //   * kBinary — the entity's every component is in the binary-covered set
    //     (IDComponent + TagComponent + TransformComponent + the OloHeaderTool
    //     auto-generated trivial component set). Stored as typed binary: fast.
    //   * kYaml   — the entity carries at least one component outside that set
    //     (a mesh, sprite, camera, script, particle system, …). Stored as the
    //     exact text SceneSerializer::SerializeEntity emits, and loaded back
    //     through the UNCHANGED SceneSerializer::DeserializeEntity path. This is
    //     correct for ANY component with zero reimplementation / drift risk; it
    //     just doesn't get the binary speedup.
    // A scene of thousands of simple entities (the #525 case) is all-kBinary and
    // gets the full speedup; a mixed scene gets a speedup proportional to its
    // simple-entity fraction; nothing is ever dropped or falls back wholesale.
    //
    // Layout (all multi-byte values little-endian, like MeshBinaryFormat.h):
    //   [FileHeader]
    //   string SceneName
    //   string SettingsYAML              — the scene doc minus its Entities
    //                                       sequence, re-emitted (tiny; reused so
    //                                       scene-level settings never drift).
    //   [EntityCount × EntityRecord]:
    //     u8     Kind (kBinary / kYaml)
    //     u64    UUID
    //     string Tag
    //     if kBinary: repeated { u32 ComponentId; <typed component payload> }
    //                 terminated by a u32 0 sentinel. ComponentId is a stable
    //                 FNV-1a-32 of the component type name (compiler-independent,
    //                 unlike entt's type_hash — so sidecars are portable).
    //     if kYaml:   string EntityYAML   (SerializeEntity output for this entity)
    //
    // Invalidation (see SceneSerializer::TryLoadBinarySidecar): the fast path runs
    // only when Magic matches, Version is in [MinSupportedVersion, CurrentVersion],
    // the recorded SceneSchemaVersion equals this build's
    // SceneSerializer::CurrentVersion (a YAML-schema bump re-derives the cache
    // rather than migrating binary bytes), and the recorded source size + timestamp
    // match the current `.olo`. Any mismatch, short read, non-finite float, or
    // unknown ComponentId abandons the fast path (destroying any entities created
    // so far) and falls back to YAML, which rewrites a fresh sidecar.
    // ============================================================================

    namespace OSceneFormat
    {
        constexpr u32 MagicNumber = 0x424E4353; // "SCNB" in little-endian
        // v2 (issue #723): CloudscapeComponent gained three volumetric
        // self-shadow fields, which the GENERATED binary block appends to its
        // payload. Component payloads are not length-prefixed — the reader
        // consumes exactly what the writer wrote — so a v1 sidecar's shorter
        // Cloudscape block would be read as if it had the new fields and every
        // subsequent read in that entity would slide. The bounds and finiteness
        // checks would probably catch it, and "probably" is the wrong bar for a
        // cache that is invisible when it works.
        //
        // MinSupportedVersion moves WITH CurrentVersion, on purpose and unlike a
        // save game: a sidecar is a derived cache, so rejecting the old one
        // costs one YAML load and a rewrite, where migrating it would mean
        // keeping every past component layout compilable forever.
        // v3 (issue #897): CameraRigComponent gained m_TargetForward, which the
        // GENERATED binary block appends to its payload — same unlength-prefixed
        // slide as v2, same remedy.
        //
        // v4 (issue #1015): eight components had their FIELDS REORDERED so the
        // struct carries no padding (Math::BitwiseEqual compares padding bytes,
        // which GCC -O3 re-materialises; see BitwiseEqualLayoutTest). The
        // generated block writes fields in declaration order, so a v3 sidecar
        // holds the same BYTE COUNT in a different order — the one case the
        // size/timestamp staleness check cannot see, because the `.olo` did not
        // change, only this build did. Reading it back would assign a bool's
        // byte to a u32 field and slide the rest of the entity. Reordering a
        // serialized component is therefore a version bump, exactly like adding
        // a field.
        //
        // v5 (issue #1119): DirectionalLightComponent's shadow depth bias
        // changed UNIT — a normalized cascade depth became a count of
        // shadow-map texels — and the field kept its size and position. This is
        // the v4 case in a subtler form: the byte count and the `.olo`'s
        // size + timestamp are all unchanged, so nothing else can tell a stale
        // sidecar from a fresh one, and reading it back would take 0.005 as
        // 0.005 TEXELS (no bias at all) where the YAML path gives the default
        // and a warning. A value's unit changing is a version bump for the same
        // reason a reordered field is.
        //
        // v6 (issue #1496): scene YAML now requires a top-level Version key
        // and is rejected without it. The sidecar is tried BEFORE the YAML
        // version check, and a v5 sidecar only records that its `.olo` parsed
        // under the old rules, so an unversioned scene with a fresh v5 sidecar
        // would still load. Sidecars written before that are invalidated; a
        // new one is written only after a YAML load that passed the check.
        //
        // v7 (issue #1533): GroomCoatShadowComponent gained the dual-scattering
        // and rest-bake switches, which change its block's byte layout, and the
        // BoneAttachment, MaterialOverrides and GroomSceneShadow components are
        // new. A v6 sidecar read against the new layout would slide every
        // entity after the first coat-shadow block.
        // v8 (#1558): GroomComponent gains its segment budget. Rebuild the
        // fixed-order binary component payload from the source YAML.
        // v9 (#1623): Cinematic and handle-backed components join the generated blocks.
        // v10 (#1929): UIDataComponent joins the binary component blocks.
        // v11 (#2078): additional fields on four UI widgets.
        // v12 (#2086): CrowdAnimationComponent gains m_ShadowCascadeMask.
        // v15 (#2215): the directional light gains two shadow fields (13 and 14 belong to open branches).
        // v16 (#2095): outlines on UI panels and buttons, wrapped text, counted icons.
        // v17 (#2190): TimeOfDayComponent loses m_SkyExposureDay and every
        // WeatherPreset gains Haze.
        constexpr u32 CurrentVersion = 17;
        constexpr u32 MinSupportedVersion = 17;

        // Per-entity storage kind (the u8 that prefixes each EntityRecord).
        enum EntityKind : u8
        {
            kBinary = 0, // typed binary component blocks
            kYaml = 1,   // SerializeEntity text (complex/uncovered components)
        };

        // ── Safety caps for deserialized counts/lengths (defence against a
        //    corrupt or truncated sidecar) ──
        constexpr u32 MaxEntityCount = 50'000'000;
        constexpr u32 MaxTagLength = 65'536; // entity tag / scene name

        // Fixed-size file header. Body (name, settings blob, entity records)
        // follows immediately after.
        struct FileHeader
        {
            u32 Magic = MagicNumber;
            u32 Version = CurrentVersion;
            u32 SceneSchemaVersion = 0; // SceneSerializer::CurrentVersion at write time
            u32 Flags = 0;              // reserved (e.g. future zlib-compressed body)
            u64 SourceFileSize = 0;     // source `.olo` size in bytes, for staleness
            u64 SourceTimestamp = 0;    // source `.olo` last-write-time count, for staleness
            u32 EntityCount = 0;
            u32 Reserved = 0; // padding / future use — keeps the header 8-byte aligned
        };
    } // namespace OSceneFormat

    // ── Compile-time ABI guard for the wire-format header ──
    // Any padding or field-order change breaks binary compatibility with
    // sidecars already on disk; bump OSceneFormat::CurrentVersion if you must.
    static_assert(std::is_trivially_copyable_v<OSceneFormat::FileHeader>);
    static_assert(std::is_standard_layout_v<OSceneFormat::FileHeader>);
    static_assert(sizeof(OSceneFormat::FileHeader) == 40);

} // namespace OloEngine
