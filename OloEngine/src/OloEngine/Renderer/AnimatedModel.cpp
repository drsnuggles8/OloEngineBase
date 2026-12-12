#include "OloEnginePCH.h"
#include "AnimatedModel.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Asset/MeshCache.h"
#include "OloEngine/Renderer/AssimpSmoothNormals.h"
#include "OloEngine/Renderer/AssimpTriangleIndices.h"
#include "OloEngine/Renderer/EmbeddedModelTexture.h"
#include "OloEngine/Renderer/GltfPhysicalMaterial.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Animation/MorphTargets/MorphTarget.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetSet.h"
#include "OloEngine/Renderer/PercentDecodingAssimpIO.h"

#include <assimp/GltfMaterial.h>
#include <assimp/config.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <ranges>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        // The ONE post-process step set for this importer. The cold import and the warm-cache
        // material rebuild both use it: the rebuild walks the processed tree and relies on
        // visiting the same meshes in the same order as the import that wrote the cache.
        //
        // NOTE: Do NOT add aiProcess_FlipUVs here. Assimp's glTF2 importer already flips V
        // internally (glTF2Importer.cpp line ~648). Adding FlipUVs would double-flip,
        // returning UVs to the original glTF convention and breaking texture mapping when
        // stbi_set_flip_vertically_on_load is active.
        constexpr u32 kAnimatedImportFlags =
            aiProcess_Triangulate |           // Make sure we get triangles
            aiProcess_GenSmoothNormals |      // Shared smooth normals when missing (#653, below)
            aiProcess_CalcTangentSpace |      // Calculate tangents and bitangents
            aiProcess_ValidateDataStructure | // Validate the imported data structure
            aiProcess_LimitBoneWeights |      // Limit bone weights to 4 per vertex
            aiProcess_SortByPType |           // Split by primitive type; drops lines/points (see below)
            aiProcess_GlobalScale;            // Apply global scale

        void ConfigureAnimatedImporter(Assimp::Importer& importer)
        {
            // A glTF's external files are named by percent-encoded URIs (#1259).
            importer.SetIOHandler(new PercentDecodingAssimpIO());
            // Only triangles are drawn. SortByPType moves line and point primitives into
            // meshes of their own and this removes those meshes. Skipping their faces one by
            // one in ProcessMesh instead left a mesh with no indices at all, which
            // MeshSource::Build cannot upload (issue #1440).
            importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE, aiPrimitiveType_POINT | aiPrimitiveType_LINE);
            // Smooth, not flat, normals for a source that has none: the static import's
            // #653 fix, which this route missed. aiProcess_GenNormals makes the mesh verbose
            // to give each face its own normal, so a rigged normal-less source arrived as
            // triangle soup, three vertices per triangle: no classic or virtual-geometry LOD
            // for the skinned mesh (#1150) and faceted shading. Same 66 degree crease limit
            // as Model.cpp. A no-op when the source already carries normals. Read through
            // ReadSceneWithSmoothNormals, which generates them correctly on indexed meshes.
            importer.SetPropertyFloat(AI_CONFIG_PP_GSN_MAX_SMOOTHING_ANGLE, 66.0f);
            // Keep the skin's joints that weight no vertex. Assimp drops them by
            // default, and they are exactly the bones other entities attach to: a
            // prop's socket, or an eye riding its eye bone (#1533). Dropped, a
            // BoneAttachmentComponent cannot find its bone and composes against the
            // parent instead -- right at the bind pose, wrong as soon as the
            // skeleton moves: the showcase dog's eyes stayed put while its head
            // turned, and rolled in their lids.
            importer.SetPropertyBool(AI_CONFIG_IMPORT_REMOVE_EMPTY_BONES, false);
        }

        // Combine multiple MeshSources into a single MeshSource for binary cache serialization.
        // Each original MeshSource becomes one submesh in the combined output.
        Ref<MeshSource> CombineMeshSourcesForCache(std::span<const Ref<MeshSource>> meshes, const Ref<Skeleton>& skeleton)
        {
            auto combined = Ref<MeshSource>::Create();
            u32 baseVertex = 0;
            u32 baseIndex = 0;

            for (const auto& src : meshes)
            {
                if (!src)
                {
                    continue;
                }

                const auto& srcVerts = src->GetVertices();
                const auto& srcIndices = src->GetIndices();

                for (i32 i = 0; i < srcVerts.Num(); ++i)
                {
                    combined->GetVertices().Add(srcVerts[i]);
                }

                for (i32 i = 0; i < srcIndices.Num(); ++i)
                {
                    combined->GetIndices().Add(srcIndices[i] + baseVertex);
                }

                for (i32 i = 0; i < src->GetBoneInfluences().Num(); ++i)
                {
                    combined->GetBoneInfluences().Add(src->GetBoneInfluences()[i]);
                }

                // Deduplicate bone info entries by bone index
                std::unordered_set<u32> existingBoneIndices;
                for (i32 j = 0; j < combined->GetBoneInfo().Num(); ++j)
                {
                    existingBoneIndices.insert(combined->GetBoneInfo()[j].m_BoneIndex);
                }
                for (i32 i = 0; i < src->GetBoneInfo().Num(); ++i)
                {
                    if (auto [_, inserted] = existingBoneIndices.insert(src->GetBoneInfo()[i].m_BoneIndex); inserted)
                    {
                        combined->GetBoneInfo().Add(src->GetBoneInfo()[i]);
                    }
                }

                // Create submesh entry for this original mesh
                Submesh submesh;
                submesh.m_BaseVertex = baseVertex;
                submesh.m_BaseIndex = baseIndex;
                submesh.m_VertexCount = static_cast<u32>(srcVerts.Num());
                submesh.m_IndexCount = static_cast<u32>(srcIndices.Num());
                submesh.m_IsRigged = src->HasBoneInfluences();

                if (!src->GetSubmeshes().IsEmpty())
                {
                    const auto& origSub = src->GetSubmeshes()[0];
                    submesh.m_MaterialIndex = origSub.m_MaterialIndex;
                    submesh.m_Transform = origSub.m_Transform;
                    submesh.m_LocalTransform = origSub.m_LocalTransform;
                    submesh.m_BoundingBox = origSub.m_BoundingBox;
                    submesh.m_NodeName = origSub.m_NodeName;
                    submesh.m_MeshName = origSub.m_MeshName;
                }

                combined->GetSubmeshes().Add(submesh);
                baseVertex += static_cast<u32>(srcVerts.Num());
                baseIndex += static_cast<u32>(srcIndices.Num());
            }

            if (skeleton)
            {
                combined->SetSkeleton(skeleton);
            }

            // Merge morph targets from all meshes into combined vertex space.
            // Each mesh's targets are expanded/remapped so vertex indices reference
            // the combined buffer. On split, the reverse extraction happens.
            {
                auto totalVertCount = static_cast<u32>(combined->GetVertices().Num());
                auto mergedSet = Ref<MorphTargetSet>::Create();
                std::unordered_map<std::string, sizet> nameToIndex; // target name -> index in mergedSet

                u32 meshBaseVertex = 0;
                for (const auto& src : meshes)
                {
                    if (!src)
                    {
                        continue;
                    }
                    auto srcVertCount = static_cast<u32>(src->GetVertices().Num());

                    if (src->HasMorphTargets())
                    {
                        for (const auto& target : src->GetMorphTargets()->Targets)
                        {
                            auto it = nameToIndex.find(target.Name);
                            if (it == nameToIndex.end())
                            {
                                // New target — create expanded dense array
                                MorphTarget combined_target;
                                combined_target.Name = target.Name;
                                combined_target.IsSparse = false;
                                combined_target.Vertices.resize(totalVertCount); // zero-initialized

                                if (target.IsSparse)
                                {
                                    for (const auto& sparse : target.SparseVertices)
                                    {
                                        if (sparse.VertexIndex < srcVertCount)
                                        {
                                            combined_target.Vertices[meshBaseVertex + sparse.VertexIndex] = sparse.Delta;
                                        }
                                    }
                                }
                                else
                                {
                                    auto copyCount = std::min(static_cast<u32>(target.Vertices.size()), srcVertCount);
                                    for (u32 v = 0; v < copyCount; ++v)
                                    {
                                        combined_target.Vertices[meshBaseVertex + v] = target.Vertices[v];
                                    }
                                }

                                nameToIndex[target.Name] = mergedSet->Targets.size();
                                mergedSet->Targets.push_back(MoveTemp(combined_target));
                            }
                            else
                            {
                                // Existing target — fill in this mesh's vertex range
                                auto& existing = mergedSet->Targets[it->second];
                                if (target.IsSparse)
                                {
                                    for (const auto& sparse : target.SparseVertices)
                                    {
                                        if (sparse.VertexIndex < srcVertCount)
                                        {
                                            existing.Vertices[meshBaseVertex + sparse.VertexIndex] = sparse.Delta;
                                        }
                                    }
                                }
                                else
                                {
                                    auto copyCount = std::min(static_cast<u32>(target.Vertices.size()), srcVertCount);
                                    for (u32 v = 0; v < copyCount; ++v)
                                    {
                                        existing.Vertices[meshBaseVertex + v] = target.Vertices[v];
                                    }
                                }
                            }
                        }
                    }

                    meshBaseVertex += srcVertCount;
                }

                if (!mergedSet->Targets.empty())
                {
                    combined->SetMorphTargets(mergedSet);
                }
            }

            // Preserve pre-optimized state from inputs so the cache round-trip
            // skips OptimizeMesh on reload (mirrors SplitCombinedMeshSource).
            // Only mark the bundle as pre-optimized when every non-null source mesh is.
            // Null entries are ignored rather than causing the flag to be false.
            //
            // A source that has been BUILT has been optimized too: Build() runs
            // OptimizeMesh on the device path and only then latches m_Built.
            // Counting only the explicit flag left every cold import's cache
            // unflagged, so a warm load ran OptimizeMesh a SECOND time and came
            // back with a different index and vertex order. Anything addressing
            // the surface by index -- a groom binding refuses a body whose
            // topology hash moved -- then broke depending on whether the cache
            // was warm (#1223; AnimatedModelCacheSurfaceTest).
            if (auto anyNonNull = std::ranges::any_of(meshes,
                                                      [](const Ref<MeshSource>& s)
                                                      { return static_cast<bool>(s); });
                anyNonNull)
            {
                if (auto allPreOpt = std::ranges::all_of(meshes,
                                                         [](const Ref<MeshSource>& src)
                                                         { return !src || src->IsPreOptimized() || src->IsBuilt(); });
                    allPreOpt)
                {
                    combined->SetPreOptimized(true);
                }
            }

            return combined;
        }

        // Split a combined MeshSource back into per-submesh MeshSources.
        bool SplitCombinedMeshSource(
            const Ref<MeshSource>& combined,
            TArray<Ref<MeshSource>>& outMeshes,
            Ref<Skeleton>& outSkeleton)
        {
            if (!combined || combined->GetSubmeshes().IsEmpty())
            {
                return false;
            }

            // Build into locals so outMeshes/outSkeleton stay untouched on failure.
            Ref<Skeleton> localSkeleton;
            if (combined->HasSkeleton())
            {
                const auto* src = combined->GetSkeleton();

                // Verify all skeleton arrays share the same bone count
                if (auto const expectedBoneCount = src->m_ParentIndices.size(); src->m_BoneNames.size() != expectedBoneCount ||
                                                                                src->m_LocalTransforms.size() != expectedBoneCount ||
                                                                                src->m_GlobalTransforms.size() != expectedBoneCount ||
                                                                                src->m_FinalBoneMatrices.size() != expectedBoneCount ||
                                                                                src->m_BindPoseMatrices.size() != expectedBoneCount ||
                                                                                src->m_InverseBindPoses.size() != expectedBoneCount ||
                                                                                src->m_BindPoseLocalTransforms.size() != expectedBoneCount ||
                                                                                src->m_BonePreTransforms.size() != expectedBoneCount)
                {
                    OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Skeleton array size mismatch "
                                   "(expected {} bones), rejecting cache",
                                   expectedBoneCount);
                    return false;
                }

                // Validate all skeleton matrices for non-finite values before copying
                auto const validateMat4Array = [](std::span<const glm::mat4> arr, const char* name) -> bool
                {
                    for (sizet i = 0; i < arr.size(); ++i)
                    {
                        const auto& m = arr[i];
                        for (int c = 0; c < 4; ++c)
                        {
                            for (int r = 0; r < 4; ++r)
                            {
                                if (!std::isfinite(m[c][r]))
                                {
                                    OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Non-finite value in cached skeleton {} "
                                                   "at bone {} element [{},{}], rejecting cache",
                                                   name, i, c, r);
                                    return false;
                                }
                            }
                        }
                    }
                    return true;
                };

                if (!validateMat4Array(src->m_LocalTransforms, "LocalTransforms") ||
                    !validateMat4Array(src->m_GlobalTransforms, "GlobalTransforms") ||
                    !validateMat4Array(src->m_FinalBoneMatrices, "FinalBoneMatrices") ||
                    !validateMat4Array(src->m_BindPoseMatrices, "BindPoseMatrices") ||
                    !validateMat4Array(src->m_InverseBindPoses, "InverseBindPoses") ||
                    !validateMat4Array(src->m_BindPoseLocalTransforms, "BindPoseLocalTransforms") ||
                    !validateMat4Array(src->m_BonePreTransforms, "BonePreTransforms"))
                {
                    return false;
                }

                localSkeleton = Ref<Skeleton>::Create();
                localSkeleton->m_ParentIndices = src->m_ParentIndices;
                localSkeleton->m_BoneNames = src->m_BoneNames;
                localSkeleton->m_LocalTransforms = src->m_LocalTransforms;
                localSkeleton->m_GlobalTransforms = src->m_GlobalTransforms;
                localSkeleton->m_FinalBoneMatrices = src->m_FinalBoneMatrices;
                localSkeleton->m_BindPoseMatrices = src->m_BindPoseMatrices;
                localSkeleton->m_InverseBindPoses = src->m_InverseBindPoses;
                localSkeleton->m_BindPoseLocalTransforms = src->m_BindPoseLocalTransforms;
                localSkeleton->m_BonePreTransforms = src->m_BonePreTransforms;
            }

            const auto& allVerts = combined->GetVertices();
            const auto& allIndices = combined->GetIndices();
            const auto& allBones = combined->GetBoneInfluences();
            const auto& allBoneInfo = combined->GetBoneInfo();

            TArray<Ref<MeshSource>> localMeshes;
            localMeshes.Reserve(combined->GetSubmeshes().Num());

            auto submeshCount = combined->GetSubmeshes().Num();
            for (i32 s = 0; s < submeshCount; ++s)
            {
                const auto& submesh = combined->GetSubmeshes()[s];

                // Validate submesh ranges against combined buffer sizes
                if (submesh.m_BaseVertex > static_cast<u32>(allVerts.Num()) ||
                    submesh.m_VertexCount > static_cast<u32>(allVerts.Num()) - submesh.m_BaseVertex ||
                    submesh.m_BaseIndex > static_cast<u32>(allIndices.Num()) ||
                    submesh.m_IndexCount > static_cast<u32>(allIndices.Num()) - submesh.m_BaseIndex)
                {
                    OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Submesh {} has out-of-range bounds, "
                                   "rejecting cache",
                                   s);
                    return false;
                }

                auto mesh = Ref<MeshSource>::Create();

                for (u32 i = 0; i < submesh.m_VertexCount; ++i)
                {
                    mesh->GetVertices().Add(allVerts[submesh.m_BaseVertex + i]);
                }

                for (u32 i = 0; i < submesh.m_IndexCount; ++i)
                {
                    u32 const orig = allIndices[submesh.m_BaseIndex + i];
                    if (orig < submesh.m_BaseVertex || orig >= submesh.m_BaseVertex + submesh.m_VertexCount)
                    {
                        OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Index {} out of submesh {} "
                                       "vertex range [{}..{}), rejecting cache",
                                       orig, s, submesh.m_BaseVertex,
                                       submesh.m_BaseVertex + submesh.m_VertexCount);
                        return false;
                    }
                    mesh->GetIndices().Add(orig - submesh.m_BaseVertex);
                }

                bool const hasBoneSlice = !allBones.IsEmpty() && submesh.m_BaseVertex + submesh.m_VertexCount <= static_cast<u32>(allBones.Num());
                if (localSkeleton && !hasBoneSlice)
                {
                    OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Bone influence data missing for rigged submesh {}, rejecting cache", s);
                    return false;
                }
                if (hasBoneSlice)
                {
                    for (u32 i = 0; i < submesh.m_VertexCount; ++i)
                    {
                        mesh->GetBoneInfluences().Add(allBones[submesh.m_BaseVertex + i]);
                    }
                }

                auto boneInfoCount = allBoneInfo.Num();
                for (i32 i = 0; i < boneInfoCount; ++i)
                {
                    mesh->GetBoneInfo().Add(allBoneInfo[i]);
                }

                Submesh newSub = submesh;
                newSub.m_BaseVertex = 0;
                newSub.m_BaseIndex = 0;
                mesh->GetSubmeshes().Add(newSub);

                mesh->SetSkeleton(localSkeleton);
                mesh->SetPreOptimized(combined->IsPreOptimized());

                // For pre-optimized meshes, generate shadow indices before Build
                // because Build skips OptimizeMesh (which normally handles it).
                if (mesh->IsPreOptimized())
                {
                    MeshOptimization::GenerateShadowIndices(*mesh);
                }
                mesh->Build();

                localMeshes.Add(mesh);
            }

            // Split combined morph targets back into per-mesh sets.
            // Combined targets are dense arrays spanning the total vertex count;
            // extract each submesh's slice and skip targets with all-zero deltas.
            constexpr f32 kMorphEpsilon = 1e-6f;
            auto isNonZeroVec3 = [](const glm::vec3& v, f32 eps)
            {
                return std::abs(v.x) > eps || std::abs(v.y) > eps || std::abs(v.z) > eps;
            };

            if (combined->HasMorphTargets())
            {
                const auto& combinedMorphs = combined->GetMorphTargets();
                auto const totalVertCount = static_cast<u32>(combined->GetVertices().Num());

                for (const auto& target : combinedMorphs->Targets)
                {
                    // Combined morph targets must be dense and span the full
                    // vertex count (CombineMeshSources always produces this
                    // layout).  Reject anything else as cache corruption.
                    if (target.IsSparse)
                    {
                        OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Combined morph target '{}' "
                                       "is sparse (expected dense), rejecting cache",
                                       target.Name);
                        return false;
                    }
                    if (static_cast<u32>(target.Vertices.size()) != totalVertCount)
                    {
                        OLO_CORE_ERROR("AnimatedModel::SplitCombinedMeshSource - Combined morph target '{}' "
                                       "has {} vertices (expected {}), rejecting cache",
                                       target.Name, target.Vertices.size(), totalVertCount);
                        return false;
                    }
                }

                for (i32 s = 0; s < submeshCount && s < localMeshes.Num(); ++s)
                {
                    const auto& submesh = combined->GetSubmeshes()[s];
                    auto meshMorphs = Ref<MorphTargetSet>::Create();

                    for (const auto& target : combinedMorphs->Targets)
                    {
                        MorphTarget localTarget;
                        localTarget.Name = target.Name;
                        localTarget.IsSparse = false;
                        localTarget.Vertices.resize(submesh.m_VertexCount);

                        bool hasNonZero = false;
                        if (!target.IsSparse && submesh.m_BaseVertex + submesh.m_VertexCount <= static_cast<u32>(target.Vertices.size()))
                        {
                            for (u32 v = 0; v < submesh.m_VertexCount; ++v)
                            {
                                localTarget.Vertices[v] = target.Vertices[submesh.m_BaseVertex + v];
                                const auto& d = localTarget.Vertices[v];
                                if (isNonZeroVec3(d.DeltaPosition, kMorphEpsilon) || isNonZeroVec3(d.DeltaNormal, kMorphEpsilon) || isNonZeroVec3(d.DeltaTangent, kMorphEpsilon))
                                {
                                    hasNonZero = true;
                                }
                            }
                        }

                        if (hasNonZero)
                        {
                            meshMorphs->Targets.push_back(MoveTemp(localTarget));
                        }
                    }

                    if (!meshMorphs->Targets.empty())
                    {
                        localMeshes[s]->SetMorphTargets(meshMorphs);
                    }
                }
            }

            // Commit — no exceptions past this point.
            outSkeleton = MoveTemp(localSkeleton);
            outMeshes = MoveTemp(localMeshes);
            return true;
        }

        // Scan directory for a file whose stem matches (case-insensitive) with any common image extension.
        // Returns empty path if nothing found.
        std::filesystem::path FindTextureInDirectory(const std::filesystem::path& directory, const std::filesystem::path& filenameHint)
        {
            static constexpr std::array<std::string_view, 7> kImageExtensions = {
                ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".dds"
            };

            std::string targetStem = filenameHint.stem().string();
            std::ranges::transform(targetStem, targetStem.begin(),
                                   [](unsigned char c)
                                   { return static_cast<char>(std::tolower(c)); });

            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
            {
                if (!entry.is_regular_file())
                {
                    continue;
                }

                const auto& entryPath = entry.path();
                std::string entryStem = entryPath.stem().string();
                std::ranges::transform(entryStem, entryStem.begin(),
                                       [](unsigned char c)
                                       { return static_cast<char>(std::tolower(c)); });

                if (entryStem != targetStem)
                {
                    continue;
                }

                std::string ext = entryPath.extension().string();
                std::ranges::transform(ext, ext.begin(),
                                       [](unsigned char c)
                                       { return static_cast<char>(std::tolower(c)); });

                if (std::ranges::find(kImageExtensions, ext) != kImageExtensions.end())
                {
                    return entryPath;
                }
            }

            return {};
        }
        // Collect material indices from the Assimp scene in DFS traversal
        // order to match the original ProcessNode order used to build m_Meshes.
        const auto CollectMaterialIndices = [](const aiNode* node, const aiScene* scene,
                                               TArray<u32>& out, auto&& self) -> void
        {
            for (u32 i = 0; i < node->mNumMeshes; ++i)
            {
                const auto* mesh = scene->mMeshes[node->mMeshes[i]];
                out.Add(mesh->mMaterialIndex);
            }
            for (u32 i = 0; i < node->mNumChildren; ++i)
            {
                self(node->mChildren[i], scene, out, self);
            }
        };

    } // anonymous namespace

    u32 AnimatedModel::ImportFlags()
    {
        return kAnimatedImportFlags;
    }

    void AnimatedModel::ConfigureImporter(Assimp::Importer& importer)
    {
        ConfigureAnimatedImporter(importer);
    }

    AnimatedModel::AnimatedModel(const std::string& path)
    {
        LoadModel(path);
    }

    void AnimatedModel::LoadModel(const std::string& path)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_INFO("AnimatedModel::LoadModel: Loading animated model from {}", path);

        // Reset per-load state so stale data from a previous load never leaks through
        // if the new load partially fails or takes a different code path.
        m_Meshes.Reset();
        m_Skeleton = nullptr;
        m_Materials.Reset();
        m_Animations.Reset();
        m_BoneInfoMap.clear();
        m_LoadedTextures.clear();
        m_SourceFile = path;
        m_HasMeshNodeTransform = false;
        m_MeshLoadedFromCache = false;
        m_MeshNodeGlobalTransform = glm::mat4(1.0f);

        // Try loading from binary cache first (skip Assimp entirely)
        std::filesystem::path sourcePath(path);
        constexpr auto kAnimCachePrefix = kCachePrefix;
        if (MeshCache::IsMeshCacheValid(sourcePath, kAnimCachePrefix))
        {
            auto cachedMesh = MeshCache::LoadMeshFromCache(sourcePath, kAnimCachePrefix);
            if (cachedMesh)
            {
                m_Directory = sourcePath.parent_path().string();

                Ref<Skeleton> skeleton;
                if (SplitCombinedMeshSource(cachedMesh, m_Meshes, skeleton))
                {
                    m_Skeleton = skeleton;

                    // Require animation cache to also be valid — an empty return is
                    // ambiguous (no clips vs. missing/corrupt .oanim).  If the animation
                    // sidecar is invalid, fall through to the full import so both halves
                    // are rebuilt together.
                    if (!MeshCache::IsAnimationCacheValid(sourcePath))
                    {
                        OLO_CORE_WARN("AnimatedModel::LoadModel: Mesh cache valid but animation cache invalid for '{}', re-importing", path);
                        m_Meshes.Reset();
                        m_Skeleton = nullptr;
                        MeshCache::InvalidateCache(sourcePath, kAnimCachePrefix);
                    }
                    else
                    {
                        m_Animations.Append(MeshCache::LoadAnimationsFromCache(sourcePath));

                        // Load materials from the source file. We must re-import with the
                        // SAME flags the fresh-load path used, otherwise Assimp can produce
                        // a different scene tree and our DFS walk below would visit meshes
                        // in a different order than what was cached.
                        {
                            Assimp::Importer matImporter;
                            ConfigureAnimatedImporter(matImporter);
                            const aiScene* matScene = ReadSceneWithSmoothNormals(matImporter, path, kAnimatedImportFlags);
                            if (matScene && !(matScene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) && matScene->mRootNode)
                            {
                                TArray<u32> materialIndices;
                                materialIndices.Reserve(static_cast<sizet>(m_Meshes.Num()));
                                CollectMaterialIndices(matScene->mRootNode, matScene, materialIndices, CollectMaterialIndices);

                                m_Materials.SetNum(m_Meshes.Num(), EAllowShrinking::No);
                                auto numMaterials = std::min<sizet>(materialIndices.Num(), static_cast<sizet>(m_Meshes.Num()));
                                for (sizet i = 0; i < numMaterials; ++i)
                                {
                                    if (materialIndices[i] < matScene->mNumMaterials)
                                    {
                                        m_Materials[i] = ProcessMaterial(matScene->mMaterials[materialIndices[i]], matScene);
                                    }
                                }
                            }
                            else
                            {
                                OLO_CORE_WARN("AnimatedModel::LoadModel: Failed to load materials from '{}' for cached geometry", path);
                                m_Materials.SetNum(m_Meshes.Num(), EAllowShrinking::No);
                            }
                        }

                        CalculateBounds();

                        // Rebuild bone name→id map from cached skeleton for FindBoneIndex()
                        if (m_Skeleton)
                        {
                            m_BoneInfoMap.clear();
                            for (sizet i = 0; i < m_Skeleton->m_BoneNames.size(); ++i)
                            {
                                BoneInfo boneInfo;
                                boneInfo.Id = static_cast<u32>(i);
                                boneInfo.Offset = m_Skeleton->m_InverseBindPoses[i];
                                m_BoneInfoMap[m_Skeleton->m_BoneNames[i]] = boneInfo;
                            }
                        }

                        OLO_CORE_INFO("AnimatedModel::LoadModel: Loaded from cache - {} meshes, {} animations",
                                      static_cast<sizet>(m_Meshes.Num()), static_cast<sizet>(m_Animations.Num()));
                        AttachOneMeshMaterialTable();
                        m_MeshLoadedFromCache = true;
                        return;
                    } // end animation-cache-valid block
                }
                else
                {
                    // SplitCombinedMeshSource failed — invalidate corrupt cache so next load re-imports
                    OLO_CORE_WARN("AnimatedModel::LoadModel: SplitCombinedMeshSource failed for '{}', invalidating cache", path);
                    m_Meshes.Reset();
                    m_Skeleton = nullptr;
                    MeshCache::InvalidateCache(sourcePath, kAnimCachePrefix);
                }
            }
            else
            {
                // LoadMeshFromCache returned nullptr despite valid timestamp — cache is likely corrupt
                OLO_CORE_WARN("AnimatedModel::LoadModel: Cache file appears valid but deserialization returned null for '{}', invalidating", path);
                MeshCache::InvalidateCache(sourcePath, kAnimCachePrefix);
            }
        }

        // Create an instance of the Importer class
        Assimp::Importer importer;

        ConfigureAnimatedImporter(importer);

        // Read the file. ReadSceneWithSmoothNormals, not ReadFile: aiProcess_GenSmoothNormals
        // alone gives every shared vertex of an indexed (glTF) mesh one face's normal.
        const aiScene* scene = ReadSceneWithSmoothNormals(importer, path, kAnimatedImportFlags);

        // Check for errors
        if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode)
        {
            OLO_CORE_ERROR("AnimatedModel::LoadModel: ASSIMP Error: {}", importer.GetErrorString());
            return;
        }

        // Store the directory path
        m_Directory = std::filesystem::path(path).parent_path().string();

        OLO_CORE_INFO("AnimatedModel::LoadModel: Scene loaded - Meshes: {}, Materials: {}, Animations: {}",
                      scene->mNumMeshes, scene->mNumMaterials, scene->mNumAnimations);

        // Process skeleton first if available
        ProcessSkeleton(scene);

        // Process all meshes (tracks mesh node's global transform for axis correction)
        ProcessNode(scene->mRootNode, scene, glm::mat4(1.0f));

        // Apply mesh node global transform correction for proper axis orientation.
        // Mesh vertices are stored in mesh-local space which may use a different
        // coordinate convention (e.g. Z-up from COLLADA). The mesh node's scene-graph
        // ancestors (like a "Z_UP" node) encode the conversion to the glTF/engine
        // Y-up system. By post-multiplying InverseBindPoses with meshNodeGlobal,
        // FinalBoneMatrices naturally includes this axis correction:
        //   FinalBone = GlobalBone * (InvBind * meshNodeGlobal)
        // At bind pose this yields meshNodeGlobal (instead of identity), correctly
        // transforming vertices from mesh-local to scene/world space.
        if (m_Skeleton && m_HasMeshNodeTransform)
        {
            for (sizet i = 0; i < m_Skeleton->m_InverseBindPoses.size(); ++i)
            {
                m_Skeleton->m_InverseBindPoses[i] = m_Skeleton->m_InverseBindPoses[i] * m_MeshNodeGlobalTransform;
                m_Skeleton->m_FinalBoneMatrices[i] = m_MeshNodeGlobalTransform;
            }
        }

        // Process animations
        ProcessAnimations(scene);

        // Calculate bounding volumes for the entire model
        CalculateBounds();

        // Save to binary cache for next load
        {
            auto combined = CreateCombinedMeshSource();
            if (combined)
            {
                MeshCache::SaveMeshToCache(sourcePath, *combined, kAnimCachePrefix);
            }
            // Always write the .oanim, even an empty one, so IsAnimationCacheValid
            // succeeds on re-load. It used to be written only with a skeleton or
            // clips; a bone-less model always had the invented skeleton then, and
            // without it (issue #1439) a clip-less morph model would miss its
            // animation cache and fully re-import on every warm load.
            MeshCache::SaveAnimationsToCache(sourcePath, GetAnimations());
        }

        AttachOneMeshMaterialTable();

        OLO_CORE_INFO("AnimatedModel::LoadModel: Successfully loaded animated model with {} meshes, {} animations",
                      static_cast<sizet>(m_Meshes.Num()), static_cast<sizet>(m_Animations.Num()));
    }

    Ref<MeshSource> AnimatedModel::CreateCombinedMeshSource() const
    {
        OLO_PROFILE_FUNCTION();

        if (m_Meshes.IsEmpty())
        {
            OLO_CORE_WARN("AnimatedModel::CreateCombinedMeshSource: No meshes to combine");
            return nullptr;
        }

        auto combined = CombineMeshSourcesForCache(GetMeshes(), m_Skeleton);
        if (!combined)
        {
            return nullptr;
        }

        // Materials. m_Materials is built ONE ENTRY PER MESH, in the same ProcessNode order
        // m_Meshes is built in (both the cold push_back in ProcessNode and the warm
        // resize + CollectMaterialIndices walk maintain that), so submesh N's material is
        // m_Materials[N] -- and the combined submeshes come out of
        // CombineMeshSourcesForCache in that same order.
        //
        // Submesh::m_MaterialIndex, however, holds the ASSIMP SCENE material index that
        // ProcessMesh copied off aiMesh::mMaterialIndex. Those two index DIFFERENT arrays
        // and only coincide when every scene material is used by exactly one mesh, in
        // order. Handing the MeshSource a table indexed one way and submeshes indexed the
        // other is the #629 failure mode verbatim: a submesh resolves someone else's
        // material, or indexes off the end into engine-default grey. Renumber to the
        // ordinal that actually addresses the table we are attaching.
        {
            TArray<Ref<Material>> materials;
            materials.Reserve(m_Materials.Num());
            for (const auto& material : m_Materials)
            {
                materials.Add(Ref<Material>::Create(material));
            }

            auto& submeshes = combined->GetSubmeshes();
            for (i32 i = 0; i < submeshes.Num(); ++i)
            {
                submeshes[i].m_MaterialIndex = (i < materials.Num())
                                                   ? static_cast<u32>(i)
                                                   : UINT32_MAX;
            }

            combined->SetImportedMaterials(MoveTemp(materials));
        }

        // Record that the SOURCE FILE was rigged so the .omesh header carries
        // FlagSourceRigged and the next, warm load routes here again without re-parsing
        // the source (issue #1272). Asked of the combined data rather than of a flag so a
        // file that reached this importer but has nothing only it can import -- an
        // unrigged, unmorphed mesh dragged in through the animated path -- is recorded
        // honestly as static. Morph targets count: Model drops them exactly as it drops
        // bones, so a morph-only file has to come back here on its warm load too.
        combined->SetSourceIsRigged(combined->HasBoneInfluences() || combined->HasMorphTargets());

        OLO_CORE_INFO("AnimatedModel::CreateCombinedMeshSource: Combined {} meshes into {} vertices, "
                      "{} indices, {} submeshes (rigged={}, morphTargets={})",
                      static_cast<sizet>(m_Meshes.Num()), combined->GetVertices().Num(), combined->GetIndices().Num(),
                      combined->GetSubmeshes().Num(), combined->HasBoneInfluences(),
                      combined->HasMorphTargets());

        return combined;
    }

    void AnimatedModel::AttachOneMeshMaterialTable()
    {
        // A one-mesh model's mesh carries its material table too (#1259), the
        // way the combined source does. Without it the mesh resolved no
        // imported material at all, so an entity with no MaterialComponent
        // drew the engine default and a MaterialOverridesComponent had nothing
        // to patch: the rigged scan head could not be made skin. m_Materials
        // holds one entry per mesh, so every submesh of the one mesh is entry 0.
        // Done once, at load, on the model's own mesh -- not by the const
        // getter, which rewrote it for every caller in turn.
        if (m_Meshes.Num() != 1 || m_Materials.IsEmpty() || !m_Meshes[0]->GetImportedMaterials().empty())
        {
            return;
        }
        TArray<Ref<Material>> materials;
        materials.Add(Ref<Material>::Create(m_Materials[0]));
        for (Submesh& submesh : m_Meshes[0]->GetSubmeshes())
        {
            submesh.m_MaterialIndex = 0;
        }
        m_Meshes[0]->SetImportedMaterials(MoveTemp(materials));
    }

    Ref<MeshSource> AnimatedModel::GetEntityMeshSource() const
    {
        if (m_Meshes.Num() <= 1)
        {
            if (m_Meshes.IsEmpty())
            {
                return nullptr;
            }
            // Its material table was attached at load (AttachOneMeshMaterialTable).
            return m_Meshes[0];
        }
        if (!m_EntityMeshSource)
        {
            m_EntityMeshSource = CreateCombinedMeshSource();
            if (m_EntityMeshSource)
            {
                // Pre-optimized, so this uploads without reordering a vertex: the
                // topology a groom binding was cooked against is the one it draws.
                m_EntityMeshSource->Build();
            }
        }
        return m_EntityMeshSource;
    }

    void AnimatedModel::ProcessNode(const aiNode* node, const aiScene* scene, const glm::mat4& parentTransform)
    {
        OLO_PROFILE_FUNCTION();

        glm::mat4 nodeTransform = AssimpMatrixToGLM(node->mTransformation);
        glm::mat4 globalTransform = parentTransform * nodeTransform;

        // Process all the node's meshes
        for (u32 i = 0; i < node->mNumMeshes; ++i)
        {
            const aiMesh* mesh = scene->mMeshes[node->mMeshes[i]];
            auto meshSource = ProcessMesh(mesh, scene, globalTransform);
            if (meshSource)
            {
                m_Meshes.Add(meshSource);

                // Store the first skinned mesh node's global transform for axis correction
                if (!m_HasMeshNodeTransform && mesh->mNumBones > 0)
                {
                    m_MeshNodeGlobalTransform = globalTransform;
                    m_HasMeshNodeTransform = true;
                }
                else if (m_HasMeshNodeTransform && mesh->mNumBones > 0)
                {
                    constexpr f32 kMatEps = 1e-4f;
                    bool same = true;
                    for (int r = 0; r < 4 && same; ++r)
                    {
                        for (int c = 0; c < 4 && same; ++c)
                        {
                            same = std::abs(m_MeshNodeGlobalTransform[r][c] - globalTransform[r][c]) < kMatEps;
                        }
                    }
                    OLO_CORE_ASSERT(same,
                                    "AnimatedModel: skinned meshes have different node transforms — axis correction may be wrong");
                }
                else
                {
                    // No additional handling required.
                }

                // Process the material for this mesh
                Material material;
                if (mesh->mMaterialIndex >= 0 && mesh->mMaterialIndex < scene->mNumMaterials)
                {
                    material = ProcessMaterial(scene->mMaterials[mesh->mMaterialIndex], scene);
                }
                else
                {
                    // Create default material if no material is found
                    auto defaultMaterialRef = Material::CreatePBR("Default Animated Material", glm::vec3(0.8f), 0.0f, 0.5f);
                    if (defaultMaterialRef)
                    {
                        material = *defaultMaterialRef; // Copy to value type for struct-like access
                    }
                    else
                    {
                        OLO_CORE_ERROR("AnimatedModel: Failed to create default PBR material");
                        // Use a minimal fallback material or skip this mesh
                        material = Material{}; // Default constructed material
                    }
                }
                m_Materials.Add(material);
            }
        }

        // Process all the node's children
        for (u32 i = 0; i < node->mNumChildren; ++i)
        {
            ProcessNode(node->mChildren[i], scene, globalTransform);
        }
    }

    Ref<MeshSource> AnimatedModel::ProcessMesh(const aiMesh* mesh, [[maybe_unused]] const aiScene* scene,
                                               const glm::mat4& nodeTransform)
    {
        OLO_PROFILE_FUNCTION();

        // A mesh with no bones has no skeleton to carry its node's transform, and this
        // importer does not run aiProcess_PreTransformVertices (that would discard the
        // bones and morph targets it exists to read). Without this a morph-only mesh on
        // a moved, turned or scaled node arrived at the origin in its own local size,
        // which the static importer never did to the same file.
        bool bakeNode = false;
        if (mesh->mNumBones == 0)
        {
            const glm::mat4 identity(1.0f);
            for (int c = 0; c < 4; ++c)
            {
                for (int r = 0; r < 4; ++r)
                {
                    bakeNode = bakeNode || std::abs(nodeTransform[c][r] - identity[c][r]) > 1.0e-6f;
                }
            }
        }
        const glm::mat3 nodeLinear(nodeTransform);
        const f32 nodeDeterminant = glm::determinant(nodeLinear);
        if (bakeNode && (!std::isfinite(nodeDeterminant) || std::abs(nodeDeterminant) < 1.0e-12f))
        {
            OLO_CORE_WARN("AnimatedModel::ProcessMesh: mesh '{}' sits on a node with a degenerate transform; "
                          "importing it in its own local space",
                          mesh->mName.C_Str());
            bakeNode = false;
        }
        const glm::mat3 nodeNormal = bakeNode ? glm::transpose(glm::inverse(nodeLinear)) : glm::mat3(1.0f);
        const auto bakePosition = [&](const glm::vec3& p)
        {
            return bakeNode ? glm::vec3(nodeTransform * glm::vec4(p, 1.0f)) : p;
        };
        const auto bakeNormal = [&](const glm::vec3& n)
        {
            if (!bakeNode)
                return n;
            const glm::vec3 turned = nodeNormal * n;
            const f32 length = glm::length(turned);
            return length > 1.0e-12f ? turned / length : n;
        };

        TArray<Vertex> vertices; // Use regular Vertex instead of specialized vertex types
        TArray<u32> indices;
        TArray<BoneInfluence> boneInfluences; // Separate bone data

        // Reserve space to reduce allocations during mesh processing
        vertices.Reserve(mesh->mNumVertices);
        indices.Reserve(mesh->mNumFaces * 3);       // Assuming triangulated mesh
        boneInfluences.Reserve(mesh->mNumVertices); // One per vertex for bone influences

        OLO_CORE_TRACE("AnimatedModel::ProcessMesh: Processing mesh with {} vertices, {} faces, {} bones",
                       mesh->mNumVertices, mesh->mNumFaces, mesh->mNumBones);

        // Process vertices (without bone data)
        for (u32 i = 0; i < mesh->mNumVertices; ++i)
        {
            Vertex vertex;

            // Position
            vertex.Position = bakePosition(glm::vec3(
                mesh->mVertices[i].x,
                mesh->mVertices[i].y,
                mesh->mVertices[i].z));

            // Normal
            if (mesh->HasNormals())
            {
                vertex.Normal = bakeNormal(glm::vec3(
                    mesh->mNormals[i].x,
                    mesh->mNormals[i].y,
                    mesh->mNormals[i].z));
            }
            else
            {
                vertex.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
            }

            // Texture coordinates
            if (mesh->mTextureCoords[0])
            {
                vertex.TexCoord = glm::vec2(
                    mesh->mTextureCoords[0][i].x,
                    mesh->mTextureCoords[0][i].y);
            }
            else
            {
                vertex.TexCoord = glm::vec2(0.0f);
            }

            vertices.Add(vertex);
        }

        // Initialize bone influences (one per vertex)
        boneInfluences.SetNum(vertices.Num(), EAllowShrinking::No);

        // Process bone data if available
        if (mesh->mNumBones > 0)
        {
            ProcessBones(mesh, boneInfluences);
        }

        // Triangles only: appending a line or point face's one or two indices would shift
        // every triangle after it (issue #1440). kAnimatedImportFlags removes line and point
        // meshes, so a skipped face here means that guarantee broke.
        if (const u32 skippedFaces = AppendTriangleIndices(*mesh, indices); skippedFaces > 0)
        {
            OLO_CORE_ERROR("AnimatedModel::ProcessMesh: mesh '{}' has {} non-triangle face(s) out of {} — "
                           "skipped; the import should have removed them",
                           mesh->mName.C_Str(), skippedFaces, mesh->mNumFaces);
        }

        // A node that mirrors (negative determinant) turns every baked triangle to face
        // the other way while its baked normal still points out. Swap two corners to turn
        // it back, as aiProcess_PreTransformVertices does on the static route.
        if (bakeNode && nodeDeterminant < 0.0f)
        {
            for (i32 i = 0; i + 2 < indices.Num(); i += 3)
            {
                std::swap(indices[i + 1], indices[i + 2]);
            }
        }

        // Store sizes before moving data to avoid use-after-move issues
        const u32 vertexCount = static_cast<u32>(vertices.Num());
        const u32 indexCount = static_cast<u32>(indices.Num());

        // Create MeshSource with separated data
        auto meshSource = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));

        // Set skeleton and bone data
        if (m_Skeleton)
        {
            meshSource->SetSkeleton(m_Skeleton);
        }

        // Copy bone influences
        meshSource->GetBoneInfluences().Empty();
        meshSource->GetBoneInfluences().Append(boneInfluences);

        OLO_CORE_TRACE("AnimatedModel::ProcessMesh: Set {} bone influences on MeshSource", meshSource->GetBoneInfluences().Num());

        // Copy bone info in correct skeleton order.
        //
        // Guarded, unlike the three lines that used to dereference m_Skeleton unconditionally
        // right after the null check above. ProcessSkeleton leaves m_Skeleton null for a
        // source with no bones, and this importer accepts any file: an unrigged mesh loaded
        // through it (an AnimationStateComponent pointed at a static .obj, say) crashed here
        // rather than loading as an unskinned mesh. A source with no skeleton has no bone
        // info to write, which is what the empty table below says.
        if (m_Skeleton)
        {
            meshSource->GetBoneInfo().SetNum(static_cast<i32>(m_Skeleton->m_BoneNames.size()), EAllowShrinking::No);

            // Initialize all entries with identity transforms and sequential IDs to ensure no uninitialized data
            for (sizet i = 0; i < m_Skeleton->m_BoneNames.size(); ++i)
            {
                meshSource->GetBoneInfo()[static_cast<i32>(i)] = { glm::mat4(1.0f), static_cast<u32>(i) };
            }

            // Overwrite entries with actual bone data from m_BoneInfoMap
            for (const auto& [boneName, boneInfo] : m_BoneInfoMap)
            {
                if (static_cast<i32>(boneInfo.Id) < meshSource->GetBoneInfo().Num())
                {
                    meshSource->GetBoneInfo()[boneInfo.Id] = { boneInfo.Offset, boneInfo.Id };
                }
            }
        }

        // Create a submesh for the entire mesh
        Submesh submesh;
        submesh.m_BaseVertex = 0;
        submesh.m_BaseIndex = 0;
        submesh.m_IndexCount = indexCount;
        submesh.m_VertexCount = vertexCount;
        submesh.m_MaterialIndex = mesh->mMaterialIndex; // Use actual material index from Assimp
        submesh.m_IsRigged = mesh->mNumBones > 0;       // Set rigged flag based on bone presence
        submesh.m_NodeName = mesh->mName.C_Str();
        meshSource->AddSubmesh(submesh);

        // Extract morph targets (blend shapes) from Assimp anim meshes
        if (mesh->mNumAnimMeshes > 0)
        {
            auto morphTargets = Ref<MorphTargetSet>::Create();
            for (u32 i = 0; i < mesh->mNumAnimMeshes; ++i)
            {
                const aiAnimMesh* animMesh = mesh->mAnimMeshes[i];
                MorphTarget target;
                // Use index-based naming to match morph mesh channel keyframes
                // from ProcessAnimations which uses "MorphTarget_<index>"
                target.Name = "MorphTarget_" + std::to_string(i);

                target.Vertices.resize(animMesh->mNumVertices);
                for (u32 v = 0; v < animMesh->mNumVertices; ++v)
                {
                    MorphTargetVertex delta;
                    if (animMesh->mVertices && mesh->mVertices)
                    {
                        delta.DeltaPosition = glm::vec3(
                            animMesh->mVertices[v].x - mesh->mVertices[v].x,
                            animMesh->mVertices[v].y - mesh->mVertices[v].y,
                            animMesh->mVertices[v].z - mesh->mVertices[v].z);
                    }

                    if (animMesh->mNormals && mesh->mNormals)
                    {
                        delta.DeltaNormal = glm::vec3(
                            animMesh->mNormals[v].x - mesh->mNormals[v].x,
                            animMesh->mNormals[v].y - mesh->mNormals[v].y,
                            animMesh->mNormals[v].z - mesh->mNormals[v].z);
                    }

                    if (animMesh->mTangents && mesh->mTangents)
                    {
                        delta.DeltaTangent = glm::vec3(
                            animMesh->mTangents[v].x - mesh->mTangents[v].x,
                            animMesh->mTangents[v].y - mesh->mTangents[v].y,
                            animMesh->mTangents[v].z - mesh->mTangents[v].z);
                    }

                    if (bakeNode)
                    {
                        // A delta is a difference of two points, so it takes the
                        // transform's linear part and not its translation. The
                        // normal's delta is the difference of the two baked
                        // normals, which a matrix applied to the delta alone is
                        // not once the node scales unevenly.
                        delta.DeltaPosition = nodeLinear * delta.DeltaPosition;
                        if (animMesh->mNormals && mesh->mNormals)
                        {
                            const glm::vec3 base(mesh->mNormals[v].x, mesh->mNormals[v].y, mesh->mNormals[v].z);
                            delta.DeltaNormal = bakeNormal(base + delta.DeltaNormal) - bakeNormal(base);
                        }
                        delta.DeltaTangent = nodeLinear * delta.DeltaTangent;
                    }

                    target.Vertices[v] = delta;
                }
                morphTargets->AddTarget(std::move(target));
            }
            meshSource->SetMorphTargets(morphTargets);
            OLO_CORE_INFO("AnimatedModel::ProcessMesh: Loaded {} morph targets for mesh '{}'",
                          morphTargets->GetTargetCount(), mesh->mName.C_Str());
        }

        // Build() internally calls OptimizeMesh (which also remaps bone influences)
        // before uploading to GPU — do NOT call OptimizeMesh separately here.
        meshSource->Build();

        // ...EXCEPT with no graphics device (OloServer, a headless cook): Build()
        // then returns before optimizing and without latching m_Built, so the
        // cache written below would hold UNoptimized, unflagged data and a later
        // warm load on a device would optimize a different input than a cold
        // import there does -- a different surface, which a groom binding
        // refuses (#1223). Optimize here and say so, so every path writes the
        // same surface.
        if (!meshSource->IsBuilt() && !meshSource->IsPreOptimized())
        {
            // Only a stream OptimizeMesh accepted is optimized; recording a refused one as
            // such would let every warm load skip the check (#1440).
            meshSource->SetPreOptimized(MeshOptimization::OptimizeMesh(*meshSource));
        }

        return meshSource;
    }

    void AnimatedModel::ProcessBones(const aiMesh* mesh, TArray<BoneInfluence>& outBoneInfluences)
    {
        OLO_PROFILE_FUNCTION();

        for (u32 boneIndex = 0; boneIndex < mesh->mNumBones; ++boneIndex)
        {
            std::string boneName = mesh->mBones[boneIndex]->mName.data;

            // Find the bone info using direct lookup from bone info map (populated during ProcessSkeleton)
            auto it = m_BoneInfoMap.find(boneName);
            if (it == m_BoneInfoMap.end())
            {
                OLO_CORE_WARN("AnimatedModel::ProcessBones: Bone '{}' not found in skeleton", boneName);
                continue;
            }

            u32 skeletonBoneId = it->second.Id;

            auto weights = mesh->mBones[boneIndex]->mWeights;
            u32 numWeights = mesh->mBones[boneIndex]->mNumWeights;

            for (u32 weightIndex = 0; weightIndex < numWeights; ++weightIndex)
            {
                u32 vertexId = weights[weightIndex].mVertexId;
                f32 weight = weights[weightIndex].mWeight;

                if (vertexId >= outBoneInfluences.Num())
                {
                    OLO_CORE_WARN("AnimatedModel::ProcessBones: Invalid vertex ID: {}", vertexId);
                    continue;
                }

                // Malformed imported weights must never reach Normalize(): a NaN
                // poisons the whole vertex, and a negative weight can cancel a
                // valid influence before the palette is uploaded.
                //
                // A ZERO weight is skipped quietly: it is how Assimp keeps a
                // joint that weights nothing -- one zero weight on vertex 0 --
                // once the importer stops dropping those joints (#1533, the eye
                // bones and sockets above). Reporting it named every such joint
                // as a malformed weight on every load of a rigged model.
                if (!std::isfinite(weight) || weight < 0.0f)
                {
                    OLO_CORE_WARN("AnimatedModel::ProcessBones: Invalid weight for vertex {}", vertexId);
                    continue;
                }
                if (weight == 0.0f)
                {
                    continue;
                }

                // Find an empty slot in the bone influence data. Slots are
                // value-initialized to bit-exact 0.0f; SetBoneData writes
                // valid non-zero weights, so a bit-exact zero check is the
                // correct sentinel (no epsilon).
                bool slotFound = false;
                constexpr f32 emptySlotSentinel = 0.0f;
                for (u32 i = 0; i < 4; ++i)
                {
                    const f32 currentWeight = outBoneInfluences[vertexId].m_Weights[i];
                    if (Math::BitwiseEqual(currentWeight, emptySlotSentinel))
                    {
                        outBoneInfluences[vertexId].SetBoneData(i, skeletonBoneId, weight);
                        slotFound = true;
                        break;
                    }
                }

                if (!slotFound)
                {
                    OLO_CORE_WARN("AnimatedModel::ProcessBones: Vertex {} has more than 4 bone influences, ignoring extra bones", vertexId);
                }
            }
        }

        // Normalize bone weights for all vertices
        for (auto& influence : outBoneInfluences)
        {
            influence.Normalize();
        }
    }

    void AnimatedModel::ProcessSkeleton(const aiScene* scene)
    {
        OLO_PROFILE_FUNCTION();

        if (!scene->mRootNode)
        {
            OLO_CORE_WARN("AnimatedModel::ProcessSkeleton: No root node found");
            return;
        }

        // Count total bones across all meshes and collect bone info
        std::unordered_set<std::string> uniqueBoneNames;
        std::unordered_map<std::string, glm::mat4> boneOffsetMatrices;

        for (u32 i = 0; i < scene->mNumMeshes; ++i)
        {
            const aiMesh* mesh = scene->mMeshes[i];
            for (u32 j = 0; j < mesh->mNumBones; ++j)
            {
                std::string boneName = mesh->mBones[j]->mName.data;
                uniqueBoneNames.insert(boneName);
                // Store the offset matrix for this bone
                boneOffsetMatrices[boneName] = AssimpMatrixToGLM(mesh->mBones[j]->mOffsetMatrix);
            }
        }

        // No bones, no skeleton (issue #1439). This used to invent a one-bone
        // "Root" skeleton, which every consumer then took at its word:
        // PopulateAnimatedEntity added a SkeletonComponent, the entity was drawn by
        // the SKINNED path, and a morph-only face -- a blend-shape rig with no bones
        // -- could not be built in the editor at all. The invented skeleton also had
        // no bind-pose locals, so writing it to the .omesh logged an error on every
        // import. A null skeleton is the honest answer, and every reader of
        // m_Skeleton in this file already guards for it.
        if (uniqueBoneNames.empty())
        {
            OLO_CORE_INFO("AnimatedModel::ProcessSkeleton: No bones found, so no skeleton");
            m_Skeleton = nullptr;
            return;
        }

        OLO_CORE_INFO("AnimatedModel::ProcessSkeleton: Found {} unique bones", uniqueBoneNames.size());

        // Create skeleton with the correct number of bones
        m_Skeleton = Ref<Skeleton>::Create(uniqueBoneNames.size());

        // Build bone hierarchy by traversing the node tree (DFS order).
        // Assigning indices during DFS guarantees topological ordering:
        // every parent bone receives a lower index than its children,
        // which is required by the iterative global-transform computation.
        // Non-bone nodes between bones have constant transforms that we
        // accumulate into m_BonePreTransforms for animation playback.
        std::unordered_map<std::string, u32> boneNameToIndex;
        u32 nextBoneIndex = 0;

        std::function<void(const aiNode*, i32, const glm::mat4&)> traverseNode =
            [this, &uniqueBoneNames, &boneNameToIndex, &nextBoneIndex, &traverseNode](const aiNode* node, i32 parentBoneIndex, const glm::mat4& accumulatedNonBoneTransform)
        {
            std::string nodeName = node->mName.data;

            i32 currentBoneIndex = -1;
            glm::mat4 nextAccumulated = glm::mat4(1.0f);

            // Is this node a bone that hasn't been assigned an index yet?
            if (uniqueBoneNames.count(nodeName) && !boneNameToIndex.count(nodeName))
            {
                currentBoneIndex = static_cast<i32>(nextBoneIndex);
                boneNameToIndex[nodeName] = nextBoneIndex;

                m_Skeleton->m_BoneNames[nextBoneIndex] = nodeName;
                m_Skeleton->m_ParentIndices[nextBoneIndex] = parentBoneIndex;
                m_Skeleton->m_LocalTransforms[nextBoneIndex] = AssimpMatrixToGLM(node->mTransformation);
                m_Skeleton->m_BonePreTransforms[nextBoneIndex] = accumulatedNonBoneTransform;
                m_Skeleton->m_GlobalTransforms[nextBoneIndex] = glm::mat4(1.0f);
                m_Skeleton->m_FinalBoneMatrices[nextBoneIndex] = glm::mat4(1.0f);

                ++nextBoneIndex;
                // Reset accumulation — child bones start fresh relative to this bone
                nextAccumulated = glm::mat4(1.0f);
            }
            else if (!uniqueBoneNames.count(nodeName))
            {
                // Non-bone node: accumulate its transform for descendant bones
                nextAccumulated = accumulatedNonBoneTransform * AssimpMatrixToGLM(node->mTransformation);
            }
            else
            {
                // Bone already visited (DAG guard) — just propagate as parent
                currentBoneIndex = static_cast<i32>(boneNameToIndex[nodeName]);
                nextAccumulated = glm::mat4(1.0f);
            }

            // Recursively process children
            for (u32 i = 0; i < node->mNumChildren; ++i)
            {
                traverseNode(node->mChildren[i],
                             (currentBoneIndex != -1) ? currentBoneIndex : parentBoneIndex,
                             nextAccumulated);
            }
        };

        // Start traversal from root node with identity accumulation
        traverseNode(scene->mRootNode, -1, glm::mat4(1.0f));

        // Compute initial global transforms based on hierarchy
        // Pre-transforms account for non-bone intermediate nodes
        for (sizet i = 0; i < m_Skeleton->m_LocalTransforms.size(); ++i)
        {
            i32 parent = m_Skeleton->m_ParentIndices[i];
            if (parent >= 0)
                m_Skeleton->m_GlobalTransforms[i] = m_Skeleton->m_GlobalTransforms[parent] * m_Skeleton->m_BonePreTransforms[i] * m_Skeleton->m_LocalTransforms[i];
            else
                m_Skeleton->m_GlobalTransforms[i] = m_Skeleton->m_BonePreTransforms[i] * m_Skeleton->m_LocalTransforms[i];
        }

        // Set up inverse bind poses and bone info map from bone offset matrices
        for (sizet i = 0; i < m_Skeleton->m_BoneNames.size(); ++i)
        {
            const std::string& boneName = m_Skeleton->m_BoneNames[i];

            // Initialize BoneInfo for efficient lookup during mesh processing
            BoneInfo boneInfo;
            boneInfo.Id = static_cast<u32>(i);

            if (auto it = boneOffsetMatrices.find(boneName); it != boneOffsetMatrices.end())
            {
                // Use the offset matrix from the mesh bone as the inverse bind pose
                boneInfo.Offset = it->second;
                m_Skeleton->m_InverseBindPoses[i] = it->second;
                m_Skeleton->m_BindPoseMatrices[i] = glm::inverse(it->second);
            }
            else
            {
                // Fallback: calculate from current global transform
                boneInfo.Offset = glm::inverse(m_Skeleton->m_GlobalTransforms[i]);
                m_Skeleton->m_BindPoseMatrices[i] = m_Skeleton->m_GlobalTransforms[i];
                m_Skeleton->m_InverseBindPoses[i] = glm::inverse(m_Skeleton->m_GlobalTransforms[i]);
            }

            // Store in bone info map for O(1) lookup during mesh processing
            m_BoneInfoMap[boneName] = boneInfo;
        }

        // Capture the bind pose now that all local/global transforms are set.
        // This enables AnimationSystem::Update() to reset bones to their rest
        // pose each frame so non-animated bones (e.g. b_Root_00 in fox.gltf
        // which carries a -90° X rotation) are never overwritten with identity.
        m_Skeleton->SetBindPose();

        OLO_CORE_INFO("AnimatedModel::ProcessSkeleton: Created skeleton with {} bones", m_Skeleton->m_BoneNames.size());
    }

    // Binary search helper function template for finding keyframe indices
    template<typename KeyType>
    u32 FindKeyframeIndex(f64 time, u32 numKeys, const KeyType* keys)
    {
        if (numKeys == 0)
            return 0;
        if (numKeys == 1)
            return 0;

        u32 left = 0;
        u32 right = numKeys - 1;

        // Handle time beyond last keyframe
        if (time >= keys[right].mTime)
            return right - 1;

        // Handle time before first keyframe
        if (time <= keys[0].mTime)
            return 0;

        // Binary search for the correct interval
        while (left < right)
        {
            u32 mid = left + (right - left) / 2;
            if (keys[mid + 1].mTime <= time)
                left = mid + 1;
            else
                right = mid;
        }

        return left;
    }

    // Specialized template for new keyframe structures that use .Time instead of .mTime
    template<typename KeyType>
    u32 FindKeyframeIndexForBoneKeys(f64 time, u32 numKeys, const KeyType* keys)
    {
        if (numKeys == 0)
            return 0;
        if (numKeys == 1)
            return 0;

        u32 left = 0;
        u32 right = numKeys - 1;

        // Handle time beyond last keyframe
        if (time >= keys[right].Time)
            return right - 1;

        // Handle time before first keyframe
        if (time <= keys[0].Time)
            return 0;

        // Binary search for the correct interval
        while (left < right)
        {
            u32 mid = left + (right - left) / 2;
            if (keys[mid + 1].Time <= time)
                left = mid + 1;
            else
                right = mid;
        }

        return left;
    }

    // Helper functions for sampling animation data
    glm::vec3 AnimatedModel::SamplePosition(const aiNodeAnim* nodeAnim, f64 time) const
    {
        if (nodeAnim->mNumPositionKeys == 0)
            return glm::vec3(0.0f);

        if (nodeAnim->mNumPositionKeys == 1)
        {
            const aiVector3D& pos = nodeAnim->mPositionKeys[0].mValue;
            return glm::vec3(pos.x, pos.y, pos.z);
        }

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndex(time, nodeAnim->mNumPositionKeys, nodeAnim->mPositionKeys);

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= nodeAnim->mNumPositionKeys - 1)
        {
            const aiVector3D& pos = nodeAnim->mPositionKeys[nodeAnim->mNumPositionKeys - 1].mValue;
            return glm::vec3(pos.x, pos.y, pos.z);
        }

        // Interpolate between the found keyframes
        f64 t = (time - nodeAnim->mPositionKeys[keyIndex].mTime) /
                (nodeAnim->mPositionKeys[keyIndex + 1].mTime - nodeAnim->mPositionKeys[keyIndex].mTime);

        const aiVector3D& pos1 = nodeAnim->mPositionKeys[keyIndex].mValue;
        const aiVector3D& pos2 = nodeAnim->mPositionKeys[keyIndex + 1].mValue;

        return glm::mix(glm::vec3(pos1.x, pos1.y, pos1.z),
                        glm::vec3(pos2.x, pos2.y, pos2.z), (f32)t);
    }

    glm::quat AnimatedModel::SampleRotation(const aiNodeAnim* nodeAnim, f64 time) const
    {
        if (nodeAnim->mNumRotationKeys == 0)
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

        if (nodeAnim->mNumRotationKeys == 1)
        {
            const aiQuaternion& rot = nodeAnim->mRotationKeys[0].mValue;
            return glm::quat(rot.w, rot.x, rot.y, rot.z);
        }

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndex(time, nodeAnim->mNumRotationKeys, nodeAnim->mRotationKeys);

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= nodeAnim->mNumRotationKeys - 1)
        {
            const aiQuaternion& rot = nodeAnim->mRotationKeys[nodeAnim->mNumRotationKeys - 1].mValue;
            return glm::quat(rot.w, rot.x, rot.y, rot.z);
        }

        // Interpolate between the found keyframes
        f64 t = (time - nodeAnim->mRotationKeys[keyIndex].mTime) /
                (nodeAnim->mRotationKeys[keyIndex + 1].mTime - nodeAnim->mRotationKeys[keyIndex].mTime);

        const aiQuaternion& rot1 = nodeAnim->mRotationKeys[keyIndex].mValue;
        const aiQuaternion& rot2 = nodeAnim->mRotationKeys[keyIndex + 1].mValue;

        aiQuaternion result;
        aiQuaternion::Interpolate(result, rot1, rot2, (f32)t);
        return glm::quat(result.w, result.x, result.y, result.z);
    }

    glm::vec3 AnimatedModel::SampleScale(const aiNodeAnim* nodeAnim, f64 time) const
    {
        if (nodeAnim->mNumScalingKeys == 0)
            return glm::vec3(1.0f);

        if (nodeAnim->mNumScalingKeys == 1)
        {
            const aiVector3D& scale = nodeAnim->mScalingKeys[0].mValue;
            return glm::vec3(scale.x, scale.y, scale.z);
        }

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndex(time, nodeAnim->mNumScalingKeys, nodeAnim->mScalingKeys);

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= nodeAnim->mNumScalingKeys - 1)
        {
            const aiVector3D& scale = nodeAnim->mScalingKeys[nodeAnim->mNumScalingKeys - 1].mValue;
            return glm::vec3(scale.x, scale.y, scale.z);
        }

        // Interpolate between the found keyframes
        f64 t = (time - nodeAnim->mScalingKeys[keyIndex].mTime) /
                (nodeAnim->mScalingKeys[keyIndex + 1].mTime - nodeAnim->mScalingKeys[keyIndex].mTime);

        const aiVector3D& scale1 = nodeAnim->mScalingKeys[keyIndex].mValue;
        const aiVector3D& scale2 = nodeAnim->mScalingKeys[keyIndex + 1].mValue;

        return glm::mix(glm::vec3(scale1.x, scale1.y, scale1.z),
                        glm::vec3(scale2.x, scale2.y, scale2.z), (f32)t);
    }

    void AnimatedModel::ProcessAnimations(const aiScene* scene)
    {
        OLO_PROFILE_FUNCTION();

        for (u32 i = 0; i < scene->mNumAnimations; ++i)
        {
            const aiAnimation* anim = scene->mAnimations[i];

            // Guard against zero ticks-per-second (e.g. some FBX/glTF exporters
            // omit the field). Fall back to 25 tps which is a common default.
            auto const ticksPerSecond = (anim->mTicksPerSecond > 0.0) ? anim->mTicksPerSecond : 25.0;

            auto animClip = Ref<AnimationClip>::Create();
            animClip->Name = anim->mName.data;
            animClip->Duration = static_cast<f32>(anim->mDuration / ticksPerSecond);

            OLO_CORE_INFO("AnimatedModel::ProcessAnimations: Processing animation [{}] '{}' - Duration: {:.2f}s, Channels: {}",
                          i, animClip->Name.empty() ? "(unnamed)" : animClip->Name, animClip->Duration, anim->mNumChannels);

            // Process animation channels (bone animations)
            for (u32 j = 0; j < anim->mNumChannels; ++j)
            {
                const aiNodeAnim* nodeAnim = anim->mChannels[j];

                BoneAnimation boneAnim;
                boneAnim.BoneName = nodeAnim->mNodeName.data;

                // Store position keyframes directly without merging timestamps
                boneAnim.PositionKeys.reserve(nodeAnim->mNumPositionKeys);
                for (u32 k = 0; k < nodeAnim->mNumPositionKeys; ++k)
                {
                    BonePositionKey posKey;
                    posKey.Time = static_cast<f64>(nodeAnim->mPositionKeys[k].mTime / ticksPerSecond);
                    const aiVector3D& pos = nodeAnim->mPositionKeys[k].mValue;
                    posKey.Position = glm::vec3(pos.x, pos.y, pos.z);
                    boneAnim.PositionKeys.push_back(posKey);
                }

                // Store rotation keyframes directly
                boneAnim.RotationKeys.reserve(nodeAnim->mNumRotationKeys);
                for (u32 k = 0; k < nodeAnim->mNumRotationKeys; ++k)
                {
                    BoneRotationKey rotKey;
                    rotKey.Time = static_cast<f64>(nodeAnim->mRotationKeys[k].mTime / ticksPerSecond);
                    const aiQuaternion& rot = nodeAnim->mRotationKeys[k].mValue;
                    rotKey.Rotation = glm::quat(rot.w, rot.x, rot.y, rot.z);
                    boneAnim.RotationKeys.push_back(rotKey);
                }

                // Store scale keyframes directly
                boneAnim.ScaleKeys.reserve(nodeAnim->mNumScalingKeys);
                for (u32 k = 0; k < nodeAnim->mNumScalingKeys; ++k)
                {
                    BoneScaleKey scaleKey;
                    scaleKey.Time = static_cast<f64>(nodeAnim->mScalingKeys[k].mTime / ticksPerSecond);
                    const aiVector3D& scale = nodeAnim->mScalingKeys[k].mValue;
                    scaleKey.Scale = glm::vec3(scale.x, scale.y, scale.z);
                    boneAnim.ScaleKeys.push_back(scaleKey);
                }

                animClip->BoneAnimations.push_back(boneAnim);
            }

            // Import morph mesh channels as morph target keyframes
            for (u32 j = 0; j < anim->mNumMorphMeshChannels; ++j)
            {
                const aiMeshMorphAnim* morphChannel = anim->mMorphMeshChannels[j];
                for (u32 k = 0; k < morphChannel->mNumKeys; ++k)
                {
                    const aiMeshMorphKey& key = morphChannel->mKeys[k];
                    f64 timeInSeconds = key.mTime / ticksPerSecond;
                    for (u32 w = 0; w < key.mNumValuesAndWeights; ++w)
                    {
                        MorphTargetKeyframe kf;
                        kf.Time = timeInSeconds;
                        kf.TargetName = "MorphTarget_" + std::to_string(key.mValues[w]);
                        kf.Weight = static_cast<f32>(key.mWeights[w]);
                        animClip->MorphKeyframes.push_back(kf);
                    }
                }
            }

            m_Animations.Add(animClip);
        }

        OLO_CORE_INFO("AnimatedModel::ProcessAnimations: Successfully processed {} animations", static_cast<sizet>(m_Animations.Num()));
    }

    // New optimized sampling functions for separate keyframe channels
    glm::vec3 AnimatedModel::SampleBonePosition(std::span<const BonePositionKey> keys, f32 time)
    {
        if (keys.empty())
            return glm::vec3(0.0f);

        if (keys.size() == 1)
            return keys[0].Position;

        // Convert time to double for precision during search
        f64 searchTime = static_cast<f64>(time);

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndexForBoneKeys(searchTime, static_cast<u32>(keys.size()), keys.data());

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= keys.size() - 1)
            return keys[keys.size() - 1].Position;

        // Interpolate between the found keyframes
        f64 t = (searchTime - keys[keyIndex].Time) /
                (keys[keyIndex + 1].Time - keys[keyIndex].Time);

        return glm::mix(keys[keyIndex].Position, keys[keyIndex + 1].Position, static_cast<f32>(t));
    }

    glm::quat AnimatedModel::SampleBoneRotation(std::span<const BoneRotationKey> keys, f32 time)
    {
        if (keys.empty())
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

        if (keys.size() == 1)
            return keys[0].Rotation;

        // Convert time to double for precision during search
        f64 searchTime = static_cast<f64>(time);

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndexForBoneKeys(searchTime, static_cast<u32>(keys.size()), keys.data());

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= keys.size() - 1)
            return keys[keys.size() - 1].Rotation;

        // Interpolate between the found keyframes using slerp
        f64 t = (searchTime - keys[keyIndex].Time) /
                (keys[keyIndex + 1].Time - keys[keyIndex].Time);

        return glm::slerp(keys[keyIndex].Rotation, keys[keyIndex + 1].Rotation, static_cast<f32>(t));
    }

    glm::vec3 AnimatedModel::SampleBoneScale(std::span<const BoneScaleKey> keys, f32 time)
    {
        if (keys.empty())
            return glm::vec3(1.0f);

        if (keys.size() == 1)
            return keys[0].Scale;

        // Convert time to double for precision during search
        f64 searchTime = static_cast<f64>(time);

        // Find the keyframe index using binary search
        u32 keyIndex = FindKeyframeIndexForBoneKeys(searchTime, static_cast<u32>(keys.size()), keys.data());

        // Handle edge case where we're at or beyond the last keyframe
        if (keyIndex >= keys.size() - 1)
            return keys[keys.size() - 1].Scale;

        // Interpolate between the found keyframes
        f64 t = (searchTime - keys[keyIndex].Time) /
                (keys[keyIndex + 1].Time - keys[keyIndex].Time);

        return glm::mix(keys[keyIndex].Scale, keys[keyIndex + 1].Scale, static_cast<f32>(t));
    }

    TArray<Ref<Texture2D>> AnimatedModel::LoadMaterialTextures(const aiMaterial* mat, const aiTextureType type, const aiScene* scene,
                                                               i32 semanticIndex)
    {
        TArray<Ref<Texture2D>> textures;

        // No graphics device, no textures: see Model::LoadMaterialTextures (#1930).
        if (!RenderCommand::IsDeviceAvailable())
        {
            return textures;
        }

        // Colour textures (albedo / base-color / emissive) live in sRGB space
        // and need GPU linearisation. Data textures (normal / metallic /
        // roughness / AO / height) are linear and must NOT be flagged sRGB.
        const bool srgb = (type == aiTextureType_DIFFUSE ||
                           type == aiTextureType_BASE_COLOR ||
                           type == aiTextureType_EMISSIVE);
        // Cache key suffix: colour-space is part of the texture's GPU
        // identity. Two callers sharing the same on-disk path under
        // different sRGB intents must not share a cached Ref.
        const std::string_view srgbSuffix = srgb ? "|srgb" : "|linear";

        // THE SEMANTIC INDEX, when the caller named one.
        //
        // Both glTF volume/transmission textures land on
        // aiTextureType_TRANSMISSION and are told apart ONLY by semantic index:
        // 0 is KHR_materials_transmission's map, 1 is KHR_materials_volume's
        // THICKNESS map (issue #1242).
        //
        // ITERATING GetTextureCount CANNOT REACH INDEX 1, and that is the trap
        // GltfPhysicalMaterial.cpp already documents: GetTextureCount returns
        // how MANY textures carry the semantic, not the highest index in use. A
        // material with a thickness map and no transmission map has count 1, so
        // the plain loop below probes index 0 -- which is absent -- and reports
        // "no texture" about a material that has one.
        //
        // So a caller that wants a specific index says so, and gets exactly that
        // index probed rather than a count-derived guess.
        TArray<u32> semanticIndices;
        if (semanticIndex >= 0)
        {
            semanticIndices.Add(static_cast<u32>(semanticIndex));
        }
        else
        {
            for (u32 i = 0; i < mat->GetTextureCount(type); ++i)
                semanticIndices.Add(i);
        }

        for (const u32 i : semanticIndices)
        {
            aiString str;
            // CHECKED, unlike the count-driven path where the index is known to
            // exist by construction. An explicitly named index may simply be
            // absent, and an unchecked GetTexture leaves `str` untouched -- which
            // would then be read as a path and reported as a load failure rather
            // than as "this material has no such map".
            if (mat->GetTexture(type, i, &str) != AI_SUCCESS || str.length == 0)
                continue;

            std::string filename = str.C_Str();

            // A texture inside the file itself: Assimp names it "*N" (an index
            // into aiScene::mTextures) or by the embedded texture's own file
            // name, and GetEmbeddedTexture answers for both. Before the path
            // checks, because "*0" is not a path; a name that is not embedded
            // falls through to the on-disk loader below. The loader is Model's,
            // so a static and an animated import of one file cook the same copy.
            if (scene != nullptr)
            {
                if (const aiTexture* embedded = scene->GetEmbeddedTexture(str.C_Str()))
                {
                    const std::string embeddedKey = std::string{ "embedded|" } + filename + std::string(srgbSuffix);
                    if (const auto found = m_LoadedTextures.find(embeddedKey); found != m_LoadedTextures.end())
                    {
                        textures.Add(found->second);
                        continue;
                    }
                    const Ref<Texture2D> texture = LoadEmbeddedModelTexture(embedded, m_SourceFile, filename, srgb);
                    if (texture && texture->IsLoaded())
                    {
                        m_LoadedTextures[embeddedKey] = texture;
                        textures.Add(texture);
                    }
                    else
                    {
                        OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: Failed to decode embedded texture '{}'", filename);
                    }
                    continue;
                }
            }

            // Validate texture path before any load attempt — reject absolute
            // paths and parent-traversal ("..") to prevent directory escape.
            {
                std::filesystem::path filenamePath(filename);
                if (filenamePath.is_absolute())
                {
                    OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: Rejecting absolute texture path '{}'", filename);
                    continue;
                }
                bool safe = true;
                for (const auto& comp : filenamePath)
                {
                    if (comp == "..")
                    {
                        safe = false;
                        break;
                    }
                }
                if (!safe)
                {
                    OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: Rejecting texture path with traversal '{}'", filename);
                    continue;
                }
            }

            std::filesystem::path path = std::filesystem::path(m_Directory.ToStdString()) / filename;
            const std::string pathKey = path.string() + std::string(srgbSuffix);

            // Check if texture was loaded before
            if (m_LoadedTextures.find(pathKey) != m_LoadedTextures.end())
            {
                textures.Add(m_LoadedTextures[pathKey]);
            }
            else
            {
                // REGULAR-FILE CHECK FIRST (a directory "exists" too, and would reach the
                // same backend error), because the candidates below are PROBES and a
                // probe miss is not a load failure. Handing a path that is not
                // there to Texture2D::Create reaches the backend's
                // "Image texture data is null! Failed to load" ERROR, so a load
                // that ultimately succeeds through the fallback chain still
                // emitted errors on the way — Cerberus's FBX names .tga files
                // while the directory holds .png, which is exactly the case the
                // directory scan below exists to absorb (issue #1187). The one
                // honest line is the OLO_CORE_WARN at the end of the chain, when
                // EVERY candidate has failed.
                std::error_code probeEc;
                auto texture = std::filesystem::is_regular_file(path, probeEc) ? Texture2D::Create(path.string(), srgb)
                                                                               : Ref<Texture2D>{};
                // A probe that could not be ANSWERED is not the same as "absent":
                // exists() returns false for a permission or I/O failure too and
                // parks the reason in the error code. Say so, then continue the
                // chain — a later candidate may still land, but the anomaly must
                // not vanish into a successful load (CodeRabbit on #1189).
                if (probeEc)
                {
                    OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: could not probe '{}': {} — treating it as absent",
                                  path.string(), probeEc.message());
                }
                if (texture && texture->IsLoaded())
                {
                    textures.Add(texture);
                    m_LoadedTextures[pathKey] = texture;
                }
                else
                {
                    // Fallback: try preserving the relative subdirectory from the texture path
                    std::filesystem::path filenamePath(filename);
                    std::filesystem::path filenameOnly = filenamePath.filename();
                    bool loaded = false;

                    // If the texture reference has a relative subdirectory (e.g. "textures/Fur.TGA"),
                    // try scanning that subdirectory first before falling back to model root.
                    if (filenamePath.has_parent_path() && filenamePath.parent_path() != ".")
                    {
                        // Reject absolute paths or parent-traversal ("..") to prevent
                        // directory escape outside m_Directory.
                        auto parentPath = filenamePath.parent_path();
                        bool pathSafe = !filenamePath.is_absolute();
                        if (pathSafe)
                        {
                            for (const auto& comp : parentPath)
                            {
                                if (comp == "..")
                                {
                                    pathSafe = false;
                                    break;
                                }
                            }
                        }
                        if (!pathSafe)
                        {
                            OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: Rejecting unsafe texture path '{}'",
                                          filename);
                        }
                        else
                        {
                            auto subdir = std::filesystem::path(m_Directory.ToStdString()) / filenamePath.parent_path();
                            auto discovered = FindTextureInDirectory(subdir, filenameOnly);

                            // If the exact subdirectory didn't exist or had no match, try a case-insensitive
                            // directory traversal under m_Directory. Handles multi-component paths
                            // like "Textures/Characters" and case mismatches ("textures/" vs "Textures/").
                            if (discovered.empty())
                            {
                                std::filesystem::path resolvedDir = m_Directory.ToStdString();
                                bool resolved = true;

                                for (const auto& component : parentPath)
                                {
                                    std::string targetComponent = component.string();
                                    std::ranges::transform(targetComponent, targetComponent.begin(),
                                                           [](unsigned char c)
                                                           { return static_cast<char>(std::tolower(c)); });

                                    // Try exact match first
                                    if (auto exact = resolvedDir / component;
                                        std::filesystem::is_directory(exact))
                                    {
                                        resolvedDir = exact;
                                        continue;
                                    }

                                    // Case-insensitive scan of current directory
                                    bool found = false;
                                    std::error_code ec;
                                    for (const auto& dirEntry : std::filesystem::directory_iterator(resolvedDir, ec))
                                    {
                                        if (!dirEntry.is_directory(ec))
                                        {
                                            continue;
                                        }
                                        std::string entryName = dirEntry.path().filename().string();
                                        std::ranges::transform(entryName, entryName.begin(),
                                                               [](unsigned char c)
                                                               { return static_cast<char>(std::tolower(c)); });
                                        if (entryName == targetComponent)
                                        {
                                            resolvedDir = dirEntry.path();
                                            found = true;
                                            break;
                                        }
                                    }
                                    if (!found)
                                    {
                                        resolved = false;
                                        break;
                                    }
                                }

                                if (resolved)
                                {
                                    discovered = FindTextureInDirectory(resolvedDir, filenameOnly);
                                }
                            }

                            if (!discovered.empty())
                            {
                                const std::string discoveredKey = discovered.string() + std::string(srgbSuffix);
                                if (m_LoadedTextures.find(discoveredKey) != m_LoadedTextures.end())
                                {
                                    textures.Add(m_LoadedTextures[discoveredKey]);
                                    loaded = true;
                                }
                                else
                                {
                                    auto discoveredTexture = Texture2D::Create(discovered.string(), srgb);
                                    if (discoveredTexture && discoveredTexture->IsLoaded())
                                    {
                                        m_LoadedTextures[discoveredKey] = discoveredTexture;
                                        textures.Add(discoveredTexture);
                                        loaded = true;
                                    }
                                }
                            }
                        } // else (pathSafe)
                    }

                    // Fallback: try just the filename in the model root directory
                    if (!loaded)
                    {
                        std::filesystem::path fallbackPath = std::filesystem::path(m_Directory.ToStdString()) / filenameOnly;
                        const std::string fallbackPathStr = fallbackPath.string();
                        const std::string fallbackKey = fallbackPathStr + std::string(srgbSuffix);

                        if (fallbackPathStr != path.string() && m_LoadedTextures.find(fallbackKey) != m_LoadedTextures.end())
                        {
                            textures.Add(m_LoadedTextures[fallbackKey]);
                            loaded = true;
                        }
                        else if (fallbackPathStr != path.string())
                        {
                            OLO_CORE_TRACE("AnimatedModel::LoadMaterialTextures: '{}' not found, trying fallback '{}'",
                                           path.string(), fallbackPathStr);
                            std::error_code fallbackEc;
                            auto fallbackTexture = std::filesystem::is_regular_file(fallbackPathStr, fallbackEc)
                                                       ? Texture2D::Create(fallbackPathStr, srgb)
                                                       : Ref<Texture2D>{};
                            if (fallbackEc)
                            {
                                OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: could not probe '{}': {} — treating it as absent",
                                              fallbackPathStr, fallbackEc.message());
                            }
                            if (fallbackTexture && fallbackTexture->IsLoaded())
                            {
                                textures.Add(fallbackTexture);
                                m_LoadedTextures[fallbackKey] = fallbackTexture;
                                loaded = true;
                            }
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }

                    // Fallback: scan model directory for case-insensitive stem match with any image extension.
                    // Handles FBX referencing .tga when the actual file is .png, and case mismatches on Linux.
                    if (!loaded)
                    {
                        auto discovered = FindTextureInDirectory(std::filesystem::path(m_Directory.ToStdString()), filenameOnly);
                        if (!discovered.empty())
                        {
                            const std::string discoveredStr = discovered.string();
                            const std::string discoveredKey = discoveredStr + std::string(srgbSuffix);
                            OLO_CORE_TRACE("AnimatedModel::LoadMaterialTextures: Discovered '{}' via directory scan for '{}'",
                                           discoveredStr, filenameOnly.string());
                            if (m_LoadedTextures.find(discoveredKey) != m_LoadedTextures.end())
                            {
                                textures.Add(m_LoadedTextures[discoveredKey]);
                                loaded = true;
                            }
                            else
                            {
                                auto discoveredTexture = Texture2D::Create(discoveredStr, srgb);
                                if (discoveredTexture && discoveredTexture->IsLoaded())
                                {
                                    m_LoadedTextures[discoveredKey] = discoveredTexture;
                                    textures.Add(discoveredTexture);
                                    loaded = true;
                                }
                            }
                        }
                    }

                    if (!loaded)
                    {
                        OLO_CORE_WARN("AnimatedModel::LoadMaterialTextures: Failed to load texture '{}' (tried original, filename-only, and directory scan)",
                                      path.string());
                    }
                }
            }
        }

        return textures;
    }

    Material AnimatedModel::ProcessMaterial(const aiMaterial* mat, const aiScene* scene)
    {
        // Get material name
        aiString name;
        mat->Get(AI_MATKEY_NAME, name);
        std::string materialName = name.length > 0 ? name.C_Str() : "Animated Model Material";

        // Get base color factor
        aiColor3D baseColor(1.0f, 1.0f, 1.0f);
        mat->Get(AI_MATKEY_COLOR_DIFFUSE, baseColor);

        // Get metallic and roughness factors
        float metallic = 0.0f;
        float roughness = 0.5f;
        mat->Get(AI_MATKEY_METALLIC_FACTOR, metallic);
        mat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness);

        // Create material with extracted properties
        auto materialRef = Material::CreatePBR(
            materialName,
            glm::vec3(baseColor.r, baseColor.g, baseColor.b),
            metallic,
            roughness);

        Material material;
        if (materialRef)
        {
            material = *materialRef; // Copy to value type for struct-like access
        }
        else
        {
            OLO_CORE_ERROR("AnimatedModel::ProcessMaterial: Failed to create PBR material '{}'", materialName);
            // Use default constructed material as fallback
            material = Material{};
        }

        // glTF alpha mode + cutoff + double-sided (mirrors Model::ProcessMaterial).
        if (aiString alphaModeStr; mat->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaModeStr) == AI_SUCCESS)
        {
            std::string_view mode(alphaModeStr.C_Str(), alphaModeStr.length);
            if (mode == "MASK")
            {
                material.SetAlphaMode(AlphaMode::Mask);
            }
            else if (mode == "BLEND")
            {
                material.SetAlphaMode(AlphaMode::Blend);
                material.SetFlag(MaterialFlag::Blend, true);
            }
            else
            {
                // No additional handling required.
            }
        }

        if (f32 alphaCutoff = 0.5f; mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, alphaCutoff) == AI_SUCCESS)
        {
            material.SetAlphaCutoff(alphaCutoff);
        }

        if (i32 twoSided = 0; mat->Get(AI_MATKEY_TWOSIDED, twoSided) == AI_SUCCESS && twoSided != 0)
        {
            material.SetFlag(MaterialFlag::TwoSided, true);
        }

        // Physical glTF material extensions: KHR_materials_transmission,
        // _ior and _volume (issue #970). Shared with the Model import
        // route so a static and a skinned copy of the same asset shade
        // identically; a format that sets none of them is untouched.
        ImportGltfPhysicalMaterial(mat, material);

        // Load PBR textures
        auto albedoMaps = LoadMaterialTextures(mat, aiTextureType_DIFFUSE, scene);
        if (albedoMaps.IsEmpty())
        {
            // Try base color for newer PBR/glTF materials
            albedoMaps = LoadMaterialTextures(mat, aiTextureType_BASE_COLOR, scene);
        }
        if (!albedoMaps.IsEmpty())
        {
            material.SetAlbedoMap(albedoMaps[0]);
        }

        if (auto metallicRoughnessMaps = LoadMaterialTextures(mat, aiTextureType_METALNESS, scene); !metallicRoughnessMaps.IsEmpty())
        {
            material.SetMetallicRoughnessMap(metallicRoughnessMaps[0]);
        }

        if (auto normalMaps = LoadMaterialTextures(mat, aiTextureType_NORMALS, scene); !normalMaps.IsEmpty())
        {
            material.SetNormalMap(normalMaps[0]);
        }

        // Assimp's glTF2 importer files a glTF occlusionTexture under
        // aiTextureType_LIGHTMAP, not AMBIENT_OCCLUSION, so without the second
        // lookup every glTF occlusion map was dropped here while the static
        // Model route (which already falls back the same way) kept it.
        auto aoMaps = LoadMaterialTextures(mat, aiTextureType_AMBIENT_OCCLUSION, scene);
        if (aoMaps.IsEmpty())
        {
            aoMaps = LoadMaterialTextures(mat, aiTextureType_LIGHTMAP, scene);
        }
        if (!aoMaps.IsEmpty())
        {
            material.SetAOMap(aoMaps[0]);
        }

        if (auto emissiveMaps = LoadMaterialTextures(mat, aiTextureType_EMISSIVE, scene); !emissiveMaps.IsEmpty())
        {
            material.SetEmissiveMap(emissiveMaps[0]);
        }

        // THE THICKNESS MAP (issue #1242) — KHR_materials_volume's thickness
        // texture, at semantic index 1 of aiTextureType_TRANSMISSION. Index 1
        // NAMED EXPLICITLY: GetTextureCount cannot reach it, which is why
        // LoadMaterialTextures takes an index at all (see its comment).
        //
        // Linear, not sRGB — it is a thickness, not a colour, and
        // LoadMaterialTextures' srgb test already excludes this semantic.
        //
        // This closes the gap GltfPhysicalMaterial.cpp used to only COUNT:
        // before #1242 a thickness texture raised ThicknessMapsIgnored and was
        // dropped, so an authored ear arrived uniformly thick.
        if (auto thicknessMaps = LoadMaterialTextures(mat, aiTextureType_TRANSMISSION, scene, /*semanticIndex=*/1);
            !thicknessMaps.IsEmpty())
        {
            material.SetThicknessMap(thicknessMaps[0]);
        }
        else if (aiString declared; mat->GetTexture(aiTextureType_TRANSMISSION, 1, &declared) == AI_SUCCESS)
        {
            // Declared but unloadable — see the identical branch in
            // Model::ProcessMaterial. Both import routes report it, because a
            // feature added to one and not the other is how the same asset comes
            // to shade differently static vs skinned (this header's own warning).
            aiString materialName;
            mat->Get(AI_MATKEY_NAME, materialName);
            NoteThicknessMapUnloadable(materialName.C_Str(), material.GetThicknessFactor());
        }

        // Diagnostic: what textures ended up where for this material?
        {
            auto pathOrNone = [](const Ref<Texture2D>& t) -> std::string
            {
                if (!t)
                    return "<none>";
                const auto& p = t->GetPath();
                if (p.empty())
                    return "<unnamed>";
                return std::filesystem::path(p).filename().string();
            };
            // Downgraded from INFO: this fires once per material per animated
            // model load, which is too chatty for default-level logs. Flip
            // OloEngine.log to TRACE if you need the per-material dump.
            OLO_CORE_TRACE(
                "AnimatedModel::ProcessMaterial: '{}' albedo='{}' normal='{}' mr='{}' ao='{}' emissive='{}' alphaMode={} twoSided={}",
                materialName,
                pathOrNone(material.GetAlbedoMap()),
                pathOrNone(material.GetNormalMap()),
                pathOrNone(material.GetMetallicRoughnessMap()),
                pathOrNone(material.GetAOMap()),
                pathOrNone(material.GetEmissiveMap()),
                static_cast<i32>(material.GetAlphaMode()),
                material.GetFlag(MaterialFlag::TwoSided) ? "true" : "false");
        }

        // Every map is resolved: a Mask albedo gets its coverage-preserving
        // mip chain now (issue #1441).
        material.PrepareAlphaTestMips();
        return material;
    }

    void AnimatedModel::CalculateBounds()
    {
        if (m_Meshes.IsEmpty())
        {
            m_BoundingBox = BoundingBox();
            m_BoundingSphere = BoundingSphere();
            return;
        }

        // Start with the first mesh bounds
        m_BoundingBox = m_Meshes[0]->GetBoundingBox();

        // Expand to include all meshes
        for (sizet i = 1; i < static_cast<sizet>(m_Meshes.Num()); ++i)
        {
            m_BoundingBox = m_BoundingBox.Union(m_Meshes[i]->GetBoundingBox());
        }

        // Calculate bounding sphere from bounding box
        m_BoundingSphere = BoundingSphere(m_BoundingBox);
    }

    Ref<AnimationClip> AnimatedModel::GetAnimation(const std::string& name) const
    {
        for (const auto& animation : m_Animations)
        {
            if (animation->Name == name)
            {
                return animation;
            }
        }
        return nullptr;
    }

    glm::mat4 AnimatedModel::AssimpMatrixToGLM(const aiMatrix4x4& from) const
    {
        glm::mat4 to;

        to[0][0] = from.a1;
        to[1][0] = from.a2;
        to[2][0] = from.a3;
        to[3][0] = from.a4;
        to[0][1] = from.b1;
        to[1][1] = from.b2;
        to[2][1] = from.b3;
        to[3][1] = from.b4;
        to[0][2] = from.c1;
        to[1][2] = from.c2;
        to[2][2] = from.c3;
        to[3][2] = from.c4;
        to[0][3] = from.d1;
        to[1][3] = from.d2;
        to[2][3] = from.d3;
        to[3][3] = from.d4;

        return to;
    }

    u32 AnimatedModel::FindBoneIndex(const std::string& boneName)
    {
        if (auto it = m_BoneInfoMap.find(boneName); it != m_BoneInfoMap.end())
        {
            return it->second.Id;
        }
        return 0; // Default to first bone if not found
    }
} // namespace OloEngine
