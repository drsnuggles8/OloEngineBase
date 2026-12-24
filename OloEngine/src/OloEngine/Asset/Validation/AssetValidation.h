#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <filesystem>

// Headless validation of a project's art assets against its pipeline rules (#1930).
//
// A project describes each asset in a `<Name>.oloassetspec` file beside it: the parts (one glTF
// each, or an authored LOD chain), each part's kind and its declared size. The project's
// pipeline config (`ArtPipeline:` YAML) gives every kind its budgets and pivot convention and
// names the licence register. Validate() then checks, per part:
//
//   - the mesh imports through the engine's importer, in metres with +Y up: its bounding box
//     matches the declared Size and the kind's height range (a centimetre or Z-up export fails),
//     and no node carries a scale (TRS or matrix), mirrors (a negative-determinant matrix) or,
//     in a skinned file, rotates above the skeleton;
//   - the pivot convention: the middle of the base (BaseCentre), a named point at ground level
//     inside the footprint (BaseAnchor, a station's bullwheel axis) or a point at the top inside
//     the footprint (TopAnchor, a carrier hanging from its grip);
//   - the footprint: what the part stands on (its geometry at or below ground level) lies inside
//     the rectangle its spec declares, which is what a placement tool reserves for it;
//   - the triangle budget at LOD 0, and an LOD chain of at least MinLodLevels levels whose
//     triangle counts fall and whose errors rise at every step: the engine's own auto-LOD
//     chain (MeshOptimization::BuildAutoLODChain) or the authored levels, measured here;
//   - the texture budget: every map exists, is a power of two no larger than the kind allows,
//     carries saved import settings (.oloimport), and all maps together fit the memory budget;
//     a map embedded in the model file (a data: URI, a buffer view, any .glb image) fails,
//     because it can be neither budgeted nor licensed. Maps of the project's shared library
//     (LibraryRules) are checked too but count against the library's limits, not the part's:
//     the packed game holds each once, however many parts use it. ValidateLibrary() adds them up;
//   - a licence register entry on the allowlist for every file the part consists of; under a
//     per-asset root (KESTREL: Models/) the entry must name the file or its own asset folder,
//     and under a per-file root (KESTREL: Materials/, one flat folder of shared maps) the file
//     itself, so no catch-all vouches for a dropped-in third-party file.
//
// Every problem is a failure with a sentence that names the file, the measured value and the
// limit; nothing is a warning. The game owns the rules and the register (ADR 0027); this file
// owns only how they are checked. Captures are the evidence tests' job, not this one's: see
// docs/guides/kestrel-art-pipeline.md.
namespace OloEngine::AssetValidation
{
    enum class Pivot : u8
    {
        BaseCentre, // origin at the middle of the footprint, at ground level
        BaseAnchor, // origin at ground level inside the footprint, at a point its README names
        TopAnchor,  // origin at the top inside the footprint (a carrier's grip on the rope)
    };

    struct KindRules
    {
        FString Kind;
        u32 MaxTriangles = 0;    // LOD 0, all submeshes
        u32 MaxTextureSize = 0;  // largest side of any map
        f64 MaxTextureMiB = 0.0; // GPU memory of the part's own distinct maps, block-compressed, with mips
        u32 MinLodLevels = 1;    // including LOD 0
        f32 MinHeight = 0.0f;    // metres, bounding-box height
        f32 MaxHeight = 0.0f;
        f32 MaxBelowGround = 0.0f; // BaseCentre: how far a footing may reach below the origin
        Pivot PivotConvention = Pivot::BaseCentre;
        bool RequireFootprint = false; // every part of this kind declares a Footprint
    };

    // The folder of maps that parts share. An empty Root means the project has none, and every map
    // counts against the part that names it.
    struct LibraryRules
    {
        FString Root;            // relative to the asset root, ends in '/'
        u32 MaxTextureSize = 0;  // largest side of any map
        f64 MaxTextureMiB = 0.0; // GPU memory of all its maps together, block-compressed, with mips
    };

    struct LicenceEntry
    {
        FString Path; // relative to the asset root; a directory ends in '/'
        FString Licence;
        FString Notice;
    };

    // The project's licence register: the allowlist and the longest-prefix path entries. The
    // pre-commit check (scripts/check_kestrel_licence_register.py) applies the same rules: a
    // licence is allowlisted when it states Commercial: true and its Id names no non-commercial
    // (NC) licence; a file under a PerAssetRoots directory needs an entry for itself or its folder,
    // and one under a PerFileRoots directory an entry naming the file.
    struct LicenceRegister
    {
        TArray<FString> Allowlist;
        TArray<LicenceEntry> Entries;
        TArray<FString> PerAssetRoots; // e.g. "Models/": each asset folder below needs its own entry
        TArray<FString> PerFileRoots;  // e.g. "Materials/": each file below needs its own entry

        // The entry with the longest Path covering `relative` (a generic path under the asset
        // root), or nullptr.
        [[nodiscard]] const LicenceEntry* Resolve(std::string_view relative) const;
    };

    struct PipelineConfig
    {
        FString AssetRoot; // the project's Assets/ directory, generic separators
        TArray<KindRules> Kinds;
        LibraryRules Library;
        LicenceRegister Register;
        f32 SizeTolerance = 0.10f; // fraction of each declared Size component, plus 5 cm
        // An auto-LOD part must carry saved mesh import settings (<model>.oloimport).
        bool RequireMeshImportSettings = false;

        [[nodiscard]] const KindRules* FindKind(std::string_view kind) const;
    };

    struct PartSpec
    {
        FString Mesh;         // absolute, generic separators, after loading
        TArray<FString> Lods; // authored chain (LOD 0 first, absolute); empty = auto-LOD
        FString Kind;
        // Declared bounding-box extent, metres (x, y up, z). For a part that stands on the ground, y is
        // its height above the ground: the foundation below it does not count.
        glm::vec3 Size{ 0.0f };
        // Ground rectangle in the part's own space, metres: x0, z0, x1, z1. HasFootprint is
        // false for a part that hangs (a carrier) or whose kind does not require one.
        glm::vec4 Footprint{ 0.0f };
        bool HasFootprint = false;
    };

    struct AssetSpec
    {
        FString File;
        TArray<PartSpec> Parts;
    };

    struct LodMeasure
    {
        u32 Triangles = 0;
        f32 Error = 0.0f; // relative to the part's largest bounding-box side
    };

    struct PartReport
    {
        FString Mesh;
        FString Kind;
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        glm::vec3 Size{ 0.0f }; // measured as PartSpec::Size is declared: y without the foundation
        // Extent of the geometry at or below ground level (y <= 0.1 m): x0, z0, x1, z1.
        glm::vec4 Base{ 0.0f };
        bool HasBase = false;
        u32 Submeshes = 0;
        TArray<LodMeasure> Lods;
        u32 TextureCount = 0; // own and library maps
        u32 LargestTexture = 0;
        f64 TextureMiB = 0.0;        // its own maps
        f64 LibraryTextureMiB = 0.0; // the library maps it names, which other parts may name too
        TArray<FString> Failures;
    };

    struct LibraryReport
    {
        FString Directory;
        u32 TextureCount = 0;
        u32 LargestTexture = 0;
        f64 TextureMiB = 0.0;
        TArray<FString> Failures;

        [[nodiscard]] bool Passed() const;
        [[nodiscard]] FString Describe() const;
    };

    struct Report
    {
        FString Spec;
        TArray<FString> Failures; // spec-level (unreadable spec, unknown kind, ...)
        TArray<PartReport> Parts;

        [[nodiscard]] bool Passed() const;
        // Every measurement and every failure, one line each, for a log or a test message.
        [[nodiscard]] FString Describe() const;
    };

    // Throw std::runtime_error naming the file and the field on malformed input.
    [[nodiscard]] PipelineConfig LoadPipelineConfig(const std::filesystem::path& configFile, const std::filesystem::path& projectDir);
    [[nodiscard]] AssetSpec LoadAssetSpec(const std::filesystem::path& specFile);

    // Every *.oloassetspec below `root`, sorted.
    [[nodiscard]] TArray<FString> FindAssetSpecs(const std::filesystem::path& root);

    [[nodiscard]] Report Validate(const AssetSpec& spec, const PipelineConfig& config);

    // Every map in the library folder, once, whether a part names it or not.
    [[nodiscard]] LibraryReport ValidateLibrary(const PipelineConfig& config);

    // Load and validate one spec; a spec that does not load is a failed report, not a throw.
    [[nodiscard]] Report ValidateFile(const std::filesystem::path& specFile, const PipelineConfig& config);

    // Hausdorff-style distance between two triangle meshes (positions + triangle indices), as
    // the larger of: every vertex of `b` to the surface of `a`, and every triangle centroid of
    // `a` to the surface of `b`. Used to measure an authored LOD against LOD 0.
    [[nodiscard]] f32 SurfaceDeviation(const TArray<glm::vec3>& aPositions, const TArray<u32>& aIndices,
                                       const TArray<glm::vec3>& bPositions, const TArray<u32>& bIndices);
} // namespace OloEngine::AssetValidation

namespace OloEngine
{
    // Member by member, per docs/agent-rules/engine-owned-containers.md.
    template<>
    struct TIsTriviallyRelocatable<AssetValidation::KindRules>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString>;
    };
    template<>
    struct TIsTriviallyRelocatable<AssetValidation::LicenceEntry>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString>;
    };
    template<>
    struct TIsTriviallyRelocatable<AssetValidation::PartSpec>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString> && TIsTriviallyRelocatable_V<TArray<FString>> &&
                                      TIsTriviallyRelocatable_V<glm::vec3> && TIsTriviallyRelocatable_V<glm::vec4>;
    };
    template<>
    struct TIsTriviallyRelocatable<AssetValidation::PartReport>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString> && TIsTriviallyRelocatable_V<TArray<FString>> &&
                                      TIsTriviallyRelocatable_V<TArray<AssetValidation::LodMeasure>> &&
                                      TIsTriviallyRelocatable_V<glm::vec3> && TIsTriviallyRelocatable_V<glm::vec4>;
    };
} // namespace OloEngine
