#pragma once

#include "OloEngine/Core/Base.h"

#include <array>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace OloEngine
{
    // ============================================================================
    // .omesh Binary Mesh Format — Version 17 (history at CurrentVersion below)
    //
    // Layout:
    //   [FileHeader]
    //   [SectionDirectory]           — offsets + sizes for each section
    //   [Geometry Section]           — encoded vertices + indices
    //   [Submesh Section]            — submesh table
    //   [Material Section]           — material index → asset handle map
    //   [Skeleton Section]           — optional: bone hierarchy + transforms
    //   [BoneInfluence Section]      — optional: per-vertex bone weights
    //   [MorphTarget Section]        — optional: blend shape deltas
    //   [BoneInfo Section]           — optional: inverse bind poses
    //   [VirtualMesh Section]        — optional (v2+): cooked OVGM cluster-DAG blob
    //   [ImportedMaterials Section]  — optional (v4+): the materials the mesh was
    //                                  imported with (ImportedMaterialCodec blob)
    //
    // All multi-byte values are little-endian.
    // String table entries: u32 length + UTF-8 bytes (no null terminator).
    //
    // Versioning (docs/agent-rules/binary-format-versioning.md): the reader
    // accepts exactly CurrentVersion with FlagCompressed set; any other file is
    // rejected and re-imported from its source. The SectionDirectory always
    // carries kSectionCount entries.
    // ============================================================================

    namespace OMeshFormat
    {
        constexpr u32 MagicNumber = 0x4853454D; // "MESH" in little-endian
        // v3 adds no sections. It exists to INVALIDATE every v2 cache: v2 files were
        // written with Submesh::m_MaterialIndex == the submesh's own index (one material
        // slot per submesh) instead of an index into the DEDUPLICATED imported-material
        // array, so a v2 cache resolves the wrong material per submesh under the fixed
        // Model::CreateCombinedMeshSource (#629). ReadTimestamp gates cache validity on
        // Version == CurrentVersion (strict), so bumping forces one cold re-import.
        //
        // v4 appends the ImportedMaterials section: the materials the mesh was imported
        // with, so a warm cache load no longer has to re-run a full Assimp import of the
        // source file just to rebuild them (and so the asset-pack cook, which reads the
        // MeshSource, has materials to ship at all — issue #629).
        //
        // v5 adds no sections either. Like v3 it exists purely to INVALIDATE the caches
        // written before it (issue #791). A v4 file produced without a project mounted
        // recorded an EMPTY texture reference for every EMBEDDED texture — the importer
        // only cooked those into real .png assets when there was a project, so they had
        // neither a handle nor a path to record. Such a file reads back cleanly and
        // resolves materials with no albedo map, which looks like a flaky test rather
        // than a corrupt cache (the first, cold run of the day always passes). The
        // writer is fixed, but every .omesh already on a developer's disk still holds
        // the empty references, so the version must move for them to be re-imported.
        //
        // v6 appends the LightmapUVs section (issue #439): the per-vertex UV2 lightmap
        // parameterization generated at bake time (xatlas charts, or an authored second
        // UV set read at import). Persisting it here means a re-open of the project does
        // not silently drop the unwrap a bake produced — a mesh whose section is empty
        // simply has no lightmap parameterization yet.
        //
        // v7 appends no section. It exists to INVALIDATE every v6 cache, the same
        // way v3 and v5 did before it: ImportedMaterialCodec went to wire version
        // 2 for the physical glTF material fields (issue #970), and a v6 .omesh
        // holds a v1 material blob. That blob decodes perfectly well -- into
        // NEUTRAL defaults -- so without this bump an already-imported
        // transmissive glTF keeps its warm cache and renders OPAQUE, with no
        // error anywhere. ReadTimestamp gates validity on Version ==
        // CurrentVersion (strict), so moving it forces one cold re-import.
        // v8 appends no section either. It adds the FlagSourceRigged header bit below and
        // exists to INVALIDATE every v7 cache, which cannot carry it. The bit is what lets a
        // WARM cache answer "was this source file rigged?" without re-parsing the source
        // (issue #1272); a v7 file reads back with the bit clear, which is
        // indistinguishable from an honest "not rigged" -- so every rigged mesh already
        // imported down the static path would stay unskinned forever. ReadTimestamp gates
        // validity on Version == CurrentVersion (strict), so moving it forces one cold
        // re-import.
        //
        // v9 appends no section. It exists to INVALIDATE every v8 cache (issue #1223):
        // an animated model's cache was written WITHOUT FlagPreOptimized, so a warm load
        // ran OptimizeMesh a second time, and the index codec had rotated every
        // triangle's corners on the way through the file. A warm load therefore came back
        // with a different vertex and index order than the cold import, and anything
        // addressing the body by triangle corner -- a groom binding -- was refused
        // depending on whether the cache was warm. Both writers are fixed
        // (AnimatedModel counts a built source as optimized; OptimizeMesh canonicalises
        // triangle rotation), but a v8 file on disk still reads back in the old order, so
        // the version must move for it to be re-imported.
        // v10 adds no section. It invalidates v9 caches made before malformed
        // bone weights were rejected and static caches made before authored
        // node instances were kept distinct (#1350). Both branches introduced
        // a v9 writer independently, so another bump is required after merging.
        //
        // v11 adds no section. It invalidates every v10 ANIMATED cache of a bone-less
        // model (issue #1439): AnimatedModel used to invent a one-bone "Root" skeleton
        // for a source with no bones, and the warm load hands back whatever skeleton
        // the file holds, so a cached morph-only face would keep that skeleton -- and
        // keep being drawn as a skinned entity -- after the importer stopped inventing
        // it.
        //
        // v12 adds no section. It invalidates every v11 STATIC cache of a mesh with a
        // triangle whose corners share a position (issue #1440): the static import ran
        // aiProcess_FindDegenerates, which turned such a triangle into a line or point
        // face, and the index stream then shifted by one or two indices at each of them.
        // The cache stored that shifted stream, so it would keep serving a garbage mesh
        // (and a count meshoptimizer asserts on) after the importer was fixed.
        //
        // v13 adds no section. It invalidates every v12 cache because
        // ImportedMaterialCodec went to wire version 3 (#1499, the Phong type field
        // left each record) and rejects the v2 blob a v12 file holds. Without the
        // bump a warm load would decode-fail that section and serve the mesh with
        // NO materials; with it, the stale cache is re-imported once. The same bump
        // covers the static importer relocating a texture a model names at a path
        // that does not exist (cerberus.fbx's Textures\Cerberus_A.tga), which a v12
        // cache stored as a material with no albedo.
        //
        // v14 adds no section. It invalidates every v13 ANIMATED cache (issue #1533): the
        // animated importer dropped a skin's joints that weight no vertex, and those are
        // exactly the bones a BoneAttachmentComponent rides. A warm load hands back the
        // skeleton the file holds, so a cached rig would keep its missing sockets -- and a
        // groom binding cooked against the full skeleton would be refused against it --
        // after the importer began keeping them.
        //
        // v15 adds no section. It invalidates every v14 cache because ImportedMaterialCodec
        // went to wire version 4 (#1259: each record now carries the KHR_materials_volume
        // thickness map) and rejects the v3 blob a v14 file holds. Without the bump a warm
        // load would decode-fail that section and serve the mesh with NO materials.
        //
        // v16 adds no section. It invalidates every v15 cache of a source without normals.
        // The animated importer generated flat per-face normals, which split every vertex,
        // and now generates the static route's shared smooth normals (#653). Both routes
        // also stopped trusting aiProcess_GenSmoothNormals on an indexed (glTF) mesh, which
        // gave each shared vertex one face's normal (AssimpSmoothNormals.h). A warm load
        // would keep serving the old normals.
        //
        // v17 adds no section. It invalidates every v16 cache of a source with morph
        // targets and no skeleton. FlagSourceRigged below now also covers morph targets:
        // the static importer drops those exactly as it drops bones, so such a file has to
        // be routed to the animated importer too. A v16 STATIC cache of one reads back
        // with the bit clear and the file would keep loading undeformable, with its
        // MorphTargetComponent counting every weight as an unknown target.
        constexpr u32 CurrentVersion = 17;

        constexpr u32 FlagCompressed = 1;   // Payload is zlib-compressed (always set; required by the reader)
        constexpr u32 FlagPreOptimized = 2; // Mesh was already optimized before caching
        // v8+ (issue #1272): the SOURCE FILE this cache was built from contained bones
        // or, from v17, morph targets: data only the animated importer extracts.
        // Distinct from "this file has a BoneInfluence section" -- a rigged source imported
        // down the STATIC path writes no influences at all, and without this bit the cache
        // cannot say so. AssimpMeshImporter reads it from the header alone to route the
        // next load to the importer that extracts them.
        constexpr u32 FlagSourceRigged = 4;

        // ── Safety caps for deserialized counts (defence against corrupt files) ──
        constexpr u32 MaxVertexCount = 50'000'000;
        constexpr u32 MaxIndexCount = 150'000'000;
        constexpr u32 MaxSubmeshCount = 10'000;
        constexpr u32 MaxMaterialCount = 10'000;
        constexpr u32 MaxBoneCount = 1'024;
        constexpr u32 MaxMorphTargetCount = 1'000;
        constexpr u64 MaxEncodedSize = 2'000'000'000;       // 2 GB
        constexpr u64 MaxVirtualMeshBlobSize = 512'000'000; // 512 MB — OVGM cook blob cap

        // Section identifiers — the on-disk directory is indexed by these values.
        // Adding, removing or reordering one changes the layout: bump CurrentVersion.
        enum class SectionType : u16
        {
            Geometry = 0,
            Submeshes = 1,
            Materials = 2,
            Skeleton = 3,
            BoneInfluences = 4,
            MorphTargets = 5,
            BoneInfo = 6,
            VirtualMesh = 7,       // v2+: cooked OVGM cluster-DAG blob (issue #629)
            ImportedMaterials = 8, // v4+: imported-material table (issue #629)
            LightmapUVs = 9,       // v6+: per-vertex UV2 lightmap stream (issue #439)
            Count = 10             // sentinel
        };

        constexpr auto kSectionCount = std::to_underlying(SectionType::Count);

        struct FileHeader
        {
            u32 Magic = MagicNumber;
            u32 Version = CurrentVersion;
            u32 Flags = 0;                   // Bit 0: zlib-compressed payload
            u32 Checksum = 0;                // CRC32 of payload (after header)
            u64 SourceTimestamp = 0;         // Source file last-modified time (for cache invalidation)
            u64 TotalFileSize = 0;           // Total file size for integrity check
            u64 UncompressedPayloadSize = 0; // Size of payload before compression (0 if uncompressed)
        };

        struct SectionEntry
        {
            u64 Offset = 0; // Byte offset from start of file
            u64 Size = 0;   // Section size in bytes (0 = section not present)
        };

        struct SectionDirectory
        {
            std::array<SectionEntry, kSectionCount> Sections{};
        };

        // Geometry section header (immediately after geometry section offset)
        struct GeometryHeader
        {
            u32 VertexCount = 0;
            u32 IndexCount = 0;
            u32 VertexStride = 0; // sizeof(Vertex), for forward compat
            u32 ShadowIndexCount = 0;
            u64 EncodedVertexSize = 0;
            u64 EncodedIndexSize = 0;
            u64 EncodedShadowIndexSize = 0;
            // Followed by:
            //   [EncodedVertexSize bytes]  — meshoptimizer-encoded vertex data
            //   [EncodedIndexSize bytes]   — meshoptimizer-encoded index data
            //   [EncodedShadowIndexSize bytes] — meshoptimizer-encoded shadow indices
        };

        // Submesh section header
        struct SubmeshHeader
        {
            u32 SubmeshCount = 0;
            // Followed by SubmeshCount × SubmeshEntry
        };

        // Fixed-size submesh fields (written before variable-length strings)
        struct SubmeshEntry
        {
            f32 Transform[16]{};      // Column-major mat4
            f32 LocalTransform[16]{}; // Column-major mat4
            f32 BoundsMin[3]{};       // BoundingBox min
            f32 BoundsMax[3]{};       // BoundingBox max
            u32 BaseVertex = 0;
            u32 BaseIndex = 0;
            u32 MaterialIndex = 0;
            u32 IndexCount = 0;
            u32 VertexCount = 0;
            u8 IsRigged = 0;
            u8 Padding[3]{};
            // Followed by:
            //   u32 NodeNameLength + NodeName bytes
            //   u32 MeshNameLength + MeshName bytes
        };

        // Material section header
        struct MaterialHeader
        {
            u32 MaterialCount = 0;
            // Followed by MaterialCount × MaterialEntry
        };

        // Pad0 names the 4 bytes alignment puts before Handle. Left implicit they were
        // indeterminate, and Write copies the whole struct to the file, so the same mesh
        // gave different bytes from one write to the next (UBSan Linux, PR #2221).
        struct MaterialEntry
        {
            u32 Index = 0;
            u32 Pad0 = 0;
            u64 Handle = 0; // AssetHandle
        };

        // Skeleton section header
        struct SkeletonHeader
        {
            u32 BoneCount = 0;
            // Followed by:
            //   BoneCount × i32 parent indices
            //   BoneCount × mat4 local transforms
            //   BoneCount × mat4 global transforms
            //   BoneCount × mat4 bind pose matrices
            //   BoneCount × mat4 inverse bind poses
            //   BoneCount × mat4 bind pose local transforms
            //   BoneCount × mat4 bone pre-transforms
            //   BoneCount × string (u32 len + bytes) bone names
        };

        // BoneInfluence section header
        struct BoneInfluenceHeader
        {
            u32 InfluenceCount = 0;  // Should equal vertex count
            u32 InfluenceStride = 0; // sizeof(BoneInfluence)
            u64 EncodedSize = 0;
            // Followed by EncodedSize bytes of meshoptimizer-encoded data
        };

        // BoneInfo section header
        struct BoneInfoHeader
        {
            u32 BoneInfoCount = 0;
            // Followed by BoneInfoCount × BoneInfoEntry
        };

        struct BoneInfoEntry
        {
            f32 InverseBindPose[16]{}; // Column-major mat4
            u32 BoneIndex = 0;
            u32 Padding = 0;
        };

        // MorphTarget section header
        struct MorphTargetHeader
        {
            u32 TargetCount = 0;
            u32 VertexCount = 0; // Per-target vertex count (dense form)
            // Followed by TargetCount × MorphTargetEntry
        };

        struct MorphTargetEntry
        {
            u32 SparseEntryCount = 0; // 0 = dense, >0 = sparse
            // Followed by:
            //   u32 NameLength + Name bytes
            //   If sparse: SparseEntryCount × (u32 vertexIndex + MorphTargetVertex)
            //   If dense:  VertexCount × MorphTargetVertex
        };

        // VirtualMesh section header (v2+). The payload is a self-validating
        // OVGM blob (see Renderer/VirtualGeometry/VirtualMesh.h — own magic,
        // caps and cross-reference checks), stored verbatim.
        struct VirtualMeshHeader
        {
            u64 BlobSize = 0;
            // Followed by BlobSize bytes of OVGM data
        };

        // ImportedMaterials section header (v4+). The payload is a self-describing
        // ImportedMaterialCodec blob (own magic + version + caps), stored verbatim:
        // the materials the mesh was imported with, indexed by
        // Submesh::m_MaterialIndex. Textures inside it are referenced by asset
        // handle (+ a source-path fallback for the editor cache), never by pixels.
        struct ImportedMaterialsHeader
        {
            u64 BlobSize = 0;
            // Followed by BlobSize bytes of ImportedMaterialCodec data
        };

        // Lightmap UV section (v6+, issue #439). Raw — deliberately NOT
        // meshoptimizer-encoded: the stream is small (8 B/vertex), written once
        // per bake, and the whole payload already rides the optional zlib pass.
        struct LightmapUVsHeader
        {
            u32 UVCount = 0; // must equal GeometryHeader::VertexCount, or the section is rejected
            u32 Pad0 = 0;
            // Followed by UVCount * 8 bytes of tightly-packed f32 (u, v) pairs
        };

    } // namespace OMeshFormat

    // ============================================================================
    // .oanim Binary Animation Format — Version 1
    //
    // Layout:
    //   [FileHeader]
    //   [ClipCount (u32)]
    //   [ClipDirectory]  — per-clip offset + size
    //   [Clip 0 data]
    //   [Clip 1 data]
    //   ...
    //
    // Each clip:
    //   [ClipHeader]  — name, duration, channel count
    //   [BoneAnimation channels]
    //   [MorphTargetKeyframes]
    // ============================================================================

    namespace OAnimFormat
    {
        constexpr u32 MagicNumber = 0x4D494E41; // "ANIM" in little-endian
        constexpr u32 CurrentVersion = 1;
        constexpr u32 FlagCompressed = 1; // Payload is zlib-compressed

        // ── Safety caps for deserialized counts (defence against corrupt files) ──
        constexpr u32 MaxClipCount = 1'000;
        constexpr u32 MaxBoneChannelCount = 4'096;
        constexpr u32 MaxKeyCount = 1'000'000;
        constexpr u32 MaxMorphKeyframeCount = 1'000'000;

        struct FileHeader
        {
            u32 Magic = MagicNumber;
            u32 Version = CurrentVersion;
            u32 Flags = 0;    // Bit 0: zlib-compressed payload
            u32 Checksum = 0; // CRC32 of payload (after header)
            u64 SourceTimestamp = 0;
            u64 TotalFileSize = 0;
            u64 UncompressedPayloadSize = 0; // Size of payload before compression (0 if uncompressed)
        };

        struct ClipDirectoryEntry
        {
            u64 Offset = 0;
            u64 Size = 0;
        };

        struct ClipHeader
        {
            f32 Duration = 0.0f;
            u32 BoneChannelCount = 0;
            u32 MorphKeyframeCount = 0;
            u32 Reserved = 0; // For future: event marker count
            // Followed by:
            //   u32 NameLength + Name bytes
            //   BoneChannelCount × BoneChannelData
            //   MorphKeyframeCount × MorphKeyframeData
        };

        // Per-bone channel: name + keyframe arrays
        struct BoneChannelHeader
        {
            u32 PositionKeyCount = 0;
            u32 RotationKeyCount = 0;
            u32 ScaleKeyCount = 0;
            u32 Padding = 0;
            // Followed by:
            //   u32 BoneNameLength + BoneName bytes
            //   PositionKeyCount × PositionKey (f64 time + vec3)
            //   RotationKeyCount × RotationKey (f64 time + quat)
            //   ScaleKeyCount × ScaleKey (f64 time + vec3)
        };

        struct PositionKey
        {
            f64 Time;
            f32 Position[3];
            f32 Padding;
        };

        struct RotationKey
        {
            f64 Time;
            f32 Rotation[4]; // w, x, y, z
        };

        struct ScaleKey
        {
            f64 Time;
            f32 Scale[3];
            f32 Padding;
        };

        struct MorphKeyframe
        {
            f64 Time;
            f32 Weight;
            u32 Padding;
            // Followed by: u32 TargetNameLength + TargetName bytes
        };

    } // namespace OAnimFormat

    // ── Compile-time ABI guards for wire-format structs ──────────────
    // Any padding or field-order change will break binary compatibility.

    // OMeshFormat
    static_assert(std::is_trivially_copyable_v<OMeshFormat::FileHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::FileHeader>);
    static_assert(sizeof(OMeshFormat::FileHeader) == 40);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::SectionEntry>);
    static_assert(std::is_standard_layout_v<OMeshFormat::SectionEntry>);
    static_assert(sizeof(OMeshFormat::SectionEntry) == 16);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::SectionDirectory>);
    static_assert(std::is_standard_layout_v<OMeshFormat::SectionDirectory>);
    static_assert(sizeof(OMeshFormat::SectionDirectory) == 160);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::GeometryHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::GeometryHeader>);
    static_assert(sizeof(OMeshFormat::GeometryHeader) == 40);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::SubmeshHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::SubmeshHeader>);
    static_assert(sizeof(OMeshFormat::SubmeshHeader) == 4);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::SubmeshEntry>);
    static_assert(std::is_standard_layout_v<OMeshFormat::SubmeshEntry>);
    static_assert(sizeof(OMeshFormat::SubmeshEntry) == 176);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::MaterialHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::MaterialHeader>);
    static_assert(sizeof(OMeshFormat::MaterialHeader) == 4);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::MaterialEntry>);
    static_assert(std::is_standard_layout_v<OMeshFormat::MaterialEntry>);
    static_assert(sizeof(OMeshFormat::MaterialEntry) == 16);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::SkeletonHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::SkeletonHeader>);
    static_assert(sizeof(OMeshFormat::SkeletonHeader) == 4);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::BoneInfluenceHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::BoneInfluenceHeader>);
    static_assert(sizeof(OMeshFormat::BoneInfluenceHeader) == 16);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::BoneInfoHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::BoneInfoHeader>);
    static_assert(sizeof(OMeshFormat::BoneInfoHeader) == 4);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::BoneInfoEntry>);
    static_assert(std::is_standard_layout_v<OMeshFormat::BoneInfoEntry>);
    static_assert(sizeof(OMeshFormat::BoneInfoEntry) == 72);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::MorphTargetHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::MorphTargetHeader>);
    static_assert(sizeof(OMeshFormat::MorphTargetHeader) == 8);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::MorphTargetEntry>);
    static_assert(std::is_standard_layout_v<OMeshFormat::MorphTargetEntry>);
    static_assert(sizeof(OMeshFormat::MorphTargetEntry) == 4);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::VirtualMeshHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::VirtualMeshHeader>);
    static_assert(sizeof(OMeshFormat::VirtualMeshHeader) == 8);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::ImportedMaterialsHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::ImportedMaterialsHeader>);
    static_assert(sizeof(OMeshFormat::ImportedMaterialsHeader) == 8);

    static_assert(std::is_trivially_copyable_v<OMeshFormat::LightmapUVsHeader>);
    static_assert(std::is_standard_layout_v<OMeshFormat::LightmapUVsHeader>);
    static_assert(sizeof(OMeshFormat::LightmapUVsHeader) == 8);

    // No implicit padding in the integer-only structs: a padding hole is written to the
    // file as whatever the stack held, so writing one mesh twice gives different bytes.
    // The trait cannot vouch for structs holding floats; those name their padding.
    static_assert(std::has_unique_object_representations_v<OMeshFormat::FileHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::SectionDirectory>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::GeometryHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::SubmeshHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::MaterialHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::MaterialEntry>);
    static_assert(offsetof(OMeshFormat::MaterialEntry, Handle) == 8);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::SkeletonHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::BoneInfluenceHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::BoneInfoHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::MorphTargetHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::MorphTargetEntry>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::VirtualMeshHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::ImportedMaterialsHeader>);
    static_assert(std::has_unique_object_representations_v<OMeshFormat::LightmapUVsHeader>);

    // OAnimFormat
    static_assert(std::is_trivially_copyable_v<OAnimFormat::FileHeader>);
    static_assert(std::is_standard_layout_v<OAnimFormat::FileHeader>);
    static_assert(sizeof(OAnimFormat::FileHeader) == 40);
    static_assert(std::has_unique_object_representations_v<OAnimFormat::FileHeader>);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::ClipDirectoryEntry>);
    static_assert(std::is_standard_layout_v<OAnimFormat::ClipDirectoryEntry>);
    static_assert(sizeof(OAnimFormat::ClipDirectoryEntry) == 16);
    static_assert(std::has_unique_object_representations_v<OAnimFormat::ClipDirectoryEntry>);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::ClipHeader>);
    static_assert(std::is_standard_layout_v<OAnimFormat::ClipHeader>);
    static_assert(sizeof(OAnimFormat::ClipHeader) == 16);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::BoneChannelHeader>);
    static_assert(std::is_standard_layout_v<OAnimFormat::BoneChannelHeader>);
    static_assert(sizeof(OAnimFormat::BoneChannelHeader) == 16);
    static_assert(std::has_unique_object_representations_v<OAnimFormat::BoneChannelHeader>);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::PositionKey>);
    static_assert(std::is_standard_layout_v<OAnimFormat::PositionKey>);
    static_assert(sizeof(OAnimFormat::PositionKey) == 24);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::RotationKey>);
    static_assert(std::is_standard_layout_v<OAnimFormat::RotationKey>);
    static_assert(sizeof(OAnimFormat::RotationKey) == 24);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::ScaleKey>);
    static_assert(std::is_standard_layout_v<OAnimFormat::ScaleKey>);
    static_assert(sizeof(OAnimFormat::ScaleKey) == 24);

    static_assert(std::is_trivially_copyable_v<OAnimFormat::MorphKeyframe>);
    static_assert(std::is_standard_layout_v<OAnimFormat::MorphKeyframe>);
    static_assert(sizeof(OAnimFormat::MorphKeyframe) == 16);

} // namespace OloEngine
