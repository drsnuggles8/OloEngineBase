#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include <optional>
#include "JoltShapes.h"
#include "JoltBinaryStream.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/MeshColliderAsset.h"
#include "MeshColliderCache.h"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <glm/gtc/quaternion.hpp>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine
{

    using ShapeUtils::ShapeTypeToString;

    std::atomic<bool> JoltShapes::s_Initialized = false;
    FMutex JoltShapes::s_InitializationMutex;
    std::unordered_map<std::string, JPH::Ref<JPH::Shape>> JoltShapes::s_ShapeCache;
    FSharedMutex JoltShapes::s_ShapeCacheMutex;
    std::atomic<bool> JoltShapes::s_PersistentCacheEnabled = true;
    std::filesystem::path JoltShapes::s_PersistentCacheDirectory;
    FSharedMutex JoltShapes::s_PersistentCacheDirectoryMutex;

    void JoltShapes::Initialize()
    {
        // Use default cache directory with environment variable and fallback logic
        std::filesystem::path cacheDir = GetDefaultCacheDirectory();
        Initialize(cacheDir);
    }

    void JoltShapes::Initialize(const std::filesystem::path& cacheDirectory)
    {
        // Fast-path check: if already initialized, return immediately
        if (s_Initialized.load(std::memory_order_relaxed))
            return;

        // Double-checked locking: acquire initialization mutex
        TUniqueLock<FMutex> lock(s_InitializationMutex);

        // Second check: ensure only one thread performs initialization
        if (s_Initialized.load(std::memory_order_relaxed))
            return;

        // Set the cache directory
        SetPersistentCacheDirectory(cacheDirectory);

        OLO_CORE_INFO("Initializing JoltShapes system");
        {
            TUniqueLock<FSharedMutex> shapeCacheLock(s_ShapeCacheMutex);
            s_ShapeCache.clear();
        }

        // Initialize mesh collider cache
        MeshColliderCache::GetInstance().Initialize();

        // Create persistent cache directory if enabled
        if (s_PersistentCacheEnabled.load(std::memory_order_relaxed))
        {
            try
            {
                std::filesystem::path cacheDir = GetPersistentCacheDirectory();
                if (!std::filesystem::exists(cacheDir))
                {
                    std::filesystem::create_directories(cacheDir);
                }
                OLO_CORE_INFO("JoltShapes persistent cache directory: {}", cacheDir.string());
            }
            catch (const std::exception& e)
            {
                OLO_CORE_ERROR("Failed to create persistent cache directory: {}", e.what());
                s_PersistentCacheEnabled.store(false, std::memory_order_relaxed);
            }
        }

        // Mark as initialized with release semantics to ensure all prior writes are visible
        s_Initialized.store(true, std::memory_order_release);
    }

    void JoltShapes::Shutdown()
    {
        if (!s_Initialized.load(std::memory_order_acquire))
            return;

        OLO_CORE_INFO("Shutting down JoltShapes system");

        // Shutdown mesh collider cache
        MeshColliderCache::GetInstance().Shutdown();

        ClearShapeCache();
        s_Initialized.store(false, std::memory_order_release);
    }

    void JoltShapes::SetPersistentCacheDirectory(const std::filesystem::path& directory)
    {
        TUniqueLock<FSharedMutex> lock(s_PersistentCacheDirectoryMutex);
        s_PersistentCacheDirectory = directory;
    }

    std::filesystem::path JoltShapes::GetPersistentCacheDirectory()
    {
        TSharedLock<FSharedMutex> lock(s_PersistentCacheDirectoryMutex);
        return s_PersistentCacheDirectory;
    }

    std::filesystem::path JoltShapes::GetDefaultCacheDirectory()
    {
        // An explicit override wins over the default location.
        return std::filesystem::path(Levers::PhysicsCacheDir().value_or("assets/cache/shapes"));
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateBoxShape(const BoxCollider3DComponent& component, const glm::vec3& scale)
    {
        glm::vec3 scaledHalfExtents = ApplyScaleToBoxExtents(component.m_HalfExtents, scale);

        if (!ValidateBoxDimensions(scaledHalfExtents))
        {
            OLO_CORE_ERROR("Invalid box dimensions: {0}, {1}, {2}", scaledHalfExtents.x, scaledHalfExtents.y, scaledHalfExtents.z);
            return nullptr;
        }

        return CreateBoxShapeInternal(scaledHalfExtents);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateSphereShape(const SphereCollider3DComponent& component, const glm::vec3& scale)
    {
        f32 scaledRadius = ApplyScaleToSphereRadius(component.m_Radius, scale);

        if (!ValidateSphereDimensions(scaledRadius))
        {
            OLO_CORE_ERROR("Invalid sphere radius: {0}", scaledRadius);
            return nullptr;
        }

        return CreateSphereShapeInternal(scaledRadius);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateCapsuleShape(const CapsuleCollider3DComponent& component, const glm::vec3& scale)
    {
        auto [scaledRadius, scaledHalfHeight] = ApplyScaleToCapsule(component.m_Radius, component.m_HalfHeight, scale);

        if (!ValidateCapsuleDimensions(scaledRadius, scaledHalfHeight))
        {
            OLO_CORE_ERROR("Invalid capsule dimensions: radius={0}, halfHeight={1}", scaledRadius, scaledHalfHeight);
            return nullptr;
        }

        return CreateCapsuleShapeInternal(scaledRadius, scaledHalfHeight);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateMeshShape(const MeshCollider3DComponent& component, const glm::vec3& scale)
    {
        if (!ValidateMeshAsset(component.m_ColliderAsset))
        {
            OLO_CORE_ERROR("Invalid mesh collider asset handle: {0}", component.m_ColliderAsset);
            return nullptr;
        }

        return CreateMeshShapeInternal(component.m_ColliderAsset, component.m_UseComplexAsSimple, scale);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateConvexMeshShape(const ConvexMeshCollider3DComponent& component, const glm::vec3& scale)
    {
        if (!ValidateMeshAsset(component.m_ColliderAsset))
        {
            OLO_CORE_ERROR("Invalid convex mesh collider asset handle: {0}", component.m_ColliderAsset);
            return nullptr;
        }

        return CreateConvexMeshShapeInternal(component.m_ColliderAsset, component.m_ConvexRadius, scale);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateTriangleMeshShape(const TriangleMeshCollider3DComponent& component, const glm::vec3& scale)
    {
        if (!ValidateMeshAsset(component.m_ColliderAsset))
        {
            OLO_CORE_ERROR("Invalid triangle mesh collider asset handle: {0}", component.m_ColliderAsset);
            return nullptr;
        }

        return CreateTriangleMeshShapeInternal(component.m_ColliderAsset, scale);
    }

    std::vector<JoltShapes::CollectedShape> JoltShapes::CollectColliderShapesForEntity(Entity entity)
    {
        std::vector<CollectedShape> collectedShapes;

        if (!entity)
        {
            return collectedShapes;
        }

        const Scene& scene = *entity.GetScene();
        const auto pose = scene.ComputeWorldTRS(entity);
        const glm::vec3& entityScale = pose.Scale;
        // A rigid shape approximates the affine extents. Its centre can
        // still match the authored point exactly, including under shear.
        const glm::mat3 offsetToBody = entity.GetParent()
                                           ? glm::mat3_cast(glm::inverse(pose.Rotation)) * glm::mat3(scene.ComputeWorldTransform(entity))
                                           : glm::mat3(entityScale.x, 0.0f, 0.0f, 0.0f, entityScale.y, 0.0f, 0.0f, 0.0f, entityScale.z);

        // Pre-allocate vector based on potential collider count to avoid reallocations
        sizet estimatedCount = 0;
        if (entity.HasComponent<BoxCollider3DComponent>())
            ++estimatedCount;
        if (entity.HasComponent<SphereCollider3DComponent>())
            ++estimatedCount;
        if (entity.HasComponent<CapsuleCollider3DComponent>())
            ++estimatedCount;
        if (entity.HasComponent<MeshCollider3DComponent>())
            ++estimatedCount;
        if (entity.HasComponent<ConvexMeshCollider3DComponent>())
            ++estimatedCount;
        if (entity.HasComponent<TriangleMeshCollider3DComponent>())
            ++estimatedCount;

        collectedShapes.reserve(estimatedCount);

        // Check for box collider
        if (entity.HasComponent<BoxCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<BoxCollider3DComponent>();
            auto shape = CreateBoxShape(component, entityScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        // Check for sphere collider
        if (entity.HasComponent<SphereCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<SphereCollider3DComponent>();
            auto shape = CreateSphereShape(component, entityScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        // Check for capsule collider
        if (entity.HasComponent<CapsuleCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<CapsuleCollider3DComponent>();
            auto shape = CreateCapsuleShape(component, entityScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        // Check for mesh collider
        if (entity.HasComponent<MeshCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<MeshCollider3DComponent>();
            // Combine entity scale with component scale for mesh colliders
            const glm::vec3 combinedScale = entityScale * component.m_Scale;
            auto shape = CreateMeshShape(component, combinedScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        // Check for convex mesh collider
        if (entity.HasComponent<ConvexMeshCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<ConvexMeshCollider3DComponent>();
            // Combine entity scale with component scale for convex mesh colliders
            const glm::vec3 combinedScale = entityScale * component.m_Scale;
            auto shape = CreateConvexMeshShape(component, combinedScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        // Check for triangle mesh collider
        if (entity.HasComponent<TriangleMeshCollider3DComponent>())
        {
            const auto& component = entity.GetComponent<TriangleMeshCollider3DComponent>();
            // Combine entity scale with component scale for triangle mesh colliders
            const glm::vec3 combinedScale = entityScale * component.m_Scale;
            auto shape = CreateTriangleMeshShape(component, combinedScale);
            if (shape)
            {
                collectedShapes.push_back({ shape, offsetToBody * component.m_Offset });
            }
        }

        return collectedShapes;
    }

    namespace
    {
        // An entity's only collider, placed at its offset. A compound's children
        // carry their offsets, but a lone shape used to be handed to the body as it
        // was, so the offset the inspector edits, the debug draw shows and the
        // navmesh bakes moved nothing in the simulation. The offset arrives already
        // multiplied by the entity's scale (CollectColliderShapesForEntity), as the
        // shape's extents are: the navmesh, DiscoverySystem and the gizmo all put
        // the offset through the entity's matrix, and an unscaled one here would
        // put a scaled entity's collider somewhere none of them say it is.
        [[nodiscard]] JPH::Ref<JPH::Shape> PlaceLoneShape(const JPH::Ref<JPH::Shape>& shape, const glm::vec3& offset)
        {
            if (!std::isfinite(offset.x) || !std::isfinite(offset.y) || !std::isfinite(offset.z))
            {
                OLO_CORE_ERROR("Collider offset is not finite; the shape stays at the entity's origin");
                return shape;
            }
            if (glm::dot(offset, offset) <= 0.0f)
            {
                return shape;
            }
            const JPH::RotatedTranslatedShapeSettings settings(JoltUtils::ToJoltVector(offset), JPH::Quat::sIdentity(), shape);
            JPH::Shape::ShapeResult result = settings.Create();
            if (result.HasError())
            {
                OLO_CORE_ERROR("Failed to offset a collider shape: {0}", result.GetError().c_str());
                return nullptr;
            }
            return result.Get();
        }
    } // namespace

    JPH::Ref<JPH::Shape> JoltShapes::CreateCompoundShape(Entity entity, bool isMutable)
    {
        if (!entity)
        {
            OLO_CORE_ERROR("Cannot create compound shape for invalid entity");
            return nullptr;
        }

        // Collect all collider shapes using the helper
        auto collectedShapes = CollectColliderShapesForEntity(entity);

        if (collectedShapes.empty())
        {
            OLO_CORE_WARN("No valid shapes found for compound shape creation");
            return nullptr;
        }

        // If only one shape, no compound is needed: just the shape at its offset
        if (collectedShapes.size() == 1)
        {
            return PlaceLoneShape(collectedShapes[0].shape, collectedShapes[0].offset);
        }

        // Create compound shape based on mutability requirement
        if (isMutable)
        {
            // Create mutable compound shape for dynamic modification
            JPH::MutableCompoundShapeSettings mutableSettings;
            for (const auto& collectedShape : collectedShapes)
            {
                JPH::Vec3 joltOffset = JoltUtils::ToJoltVector(collectedShape.offset);
                mutableSettings.AddShape(joltOffset, JPH::Quat::sIdentity(), collectedShape.shape);
            }

            JPH::Shape::ShapeResult result = mutableSettings.Create();
            if (result.HasError())
            {
                OLO_CORE_ERROR("Failed to create mutable compound shape: {0}", result.GetError().c_str());
                return nullptr;
            }

            return result.Get();
        }
        else
        {
            // Create static compound shape for better performance when no modification is needed
            JPH::StaticCompoundShapeSettings compoundSettings;
            for (const auto& collectedShape : collectedShapes)
            {
                JPH::Vec3 joltOffset = JoltUtils::ToJoltVector(collectedShape.offset);
                compoundSettings.AddShape(joltOffset, JPH::Quat::sIdentity(), collectedShape.shape);
            }

            JPH::Shape::ShapeResult result = compoundSettings.Create();
            if (result.HasError())
            {
                OLO_CORE_ERROR("Failed to create static compound shape: {0}", result.GetError().c_str());
                return nullptr;
            }

            return result.Get();
        }
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateShapeForEntity(Entity entity)
    {
        if (!entity)
        {
            OLO_CORE_ERROR("Cannot create shape for invalid entity");
            return nullptr;
        }

        // Collect all collider shapes using the helper
        auto collectedShapes = CollectColliderShapesForEntity(entity);

        // If no colliders found, create a default box
        if (collectedShapes.empty())
        {
            OLO_CORE_WARN("No colliders found on entity {0}, creating default box shape", (u64)entity.GetUUID());
            return CreateBoxShapeInternal(glm::vec3(0.5f)); // 1x1x1 box
        }

        // If only one collider, its shape at its offset
        if (collectedShapes.size() == 1)
        {
            return PlaceLoneShape(collectedShapes[0].shape, collectedShapes[0].offset);
        }

        // Multiple colliders, create compound shape
        return CreateCompoundShape(entity, false);
    }

    JPH::Ref<JPH::Shape> JoltShapes::GetOrCreateCachedShape(const std::string& cacheKey, std::function<JPH::Ref<JPH::Shape>()> createFunc)
    {
        // First try to find with shared lock (read-only)
        {
            TSharedLock<FSharedMutex> readLock(s_ShapeCacheMutex);
            auto it = s_ShapeCache.find(cacheKey);
            if (it != s_ShapeCache.end())
            {
                return it->second;
            }
        }

        // Not found, create shape (outside lock to avoid holding during creation)
        auto shape = createFunc();
        if (shape)
        {
            // Insert with unique lock (write access)
            TUniqueLock<FSharedMutex> writeLock(s_ShapeCacheMutex);
            // Check again in case another thread inserted while we were creating
            if (auto it = s_ShapeCache.find(cacheKey); it != s_ShapeCache.end())
            {
                return it->second; // Another thread beat us to it
            }
            s_ShapeCache[cacheKey] = shape;
        }
        return shape;
    }

    void JoltShapes::ClearShapeCache()
    {
        TUniqueLock<FSharedMutex> lock(s_ShapeCacheMutex);
        s_ShapeCache.clear();
    }

    bool JoltShapes::IsShapeValid(const JPH::Shape* shape)
    {
        return shape != nullptr;
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateTerrainCollisionShape(std::span<const f32> heights, u32 resolution,
                                                                 f32 sizeX, f32 sizeZ, f32 heightScale,
                                                                 const glm::mat3& bodyBasis)
    {
        const glm::vec3 scale(bodyBasis[0].x, bodyBasis[1].y, bodyBasis[2].z);
        bool axisAligned = glm::all(glm::greaterThan(scale, glm::vec3(0.0f))) && heightScale > 0.0f;
        for (glm::length_t i = 0; i < 3 && axisAligned; ++i)
        {
            glm::vec3 residual = bodyBasis[i];
            residual[i] = 0.0f;
            axisAligned = glm::length(residual) <= 1.0e-5f * scale[i];
        }
        if (axisAligned)
            return CreateTerrainHeightFieldShape(heights, resolution, sizeX, sizeZ, heightScale, scale);

        if (resolution < 2 || heights.size() != static_cast<sizet>(resolution) * resolution ||
            heights.size() > std::numeric_limits<u32>::max() || !(sizeX > 0.0f && sizeZ > 0.0f))
            return nullptr;

        JPH::VertexList vertices;
        JPH::IndexedTriangleList triangles;
        vertices.reserve(heights.size());
        triangles.reserve(2 * static_cast<sizet>(resolution - 1) * (resolution - 1));
        const f32 cells = static_cast<f32>(resolution - 1);
        const bool mirrored = glm::determinant(bodyBasis) < 0.0f;
        for (u32 z = 0; z < resolution; ++z)
        {
            for (u32 x = 0; x < resolution; ++x)
            {
                const u32 index = z * resolution + x;
                const glm::vec3 vertex = bodyBasis * glm::vec3(x * sizeX / cells, heights[index] * heightScale, z * sizeZ / cells);
                if (!Math::IsFinite(vertex))
                    return nullptr;
                vertices.emplace_back(vertex.x, vertex.y, vertex.z);
                if (x + 1 < resolution && z + 1 < resolution)
                {
                    const u32 right = index + 1, below = index + resolution;
                    const u32 diagonal = below + 1;
                    triangles.emplace_back(index, mirrored ? diagonal : below, mirrored ? below : diagonal, 0);
                    triangles.emplace_back(index, mirrored ? right : diagonal, mirrored ? diagonal : right, 0);
                }
            }
        }
        auto result = JPH::MeshShapeSettings(std::move(vertices), std::move(triangles)).Create();
        if (result.HasError())
        {
            OLO_CORE_ERROR("Cannot build transformed terrain collision: {}", result.GetError().c_str());
            return nullptr;
        }
        return result.Get();
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateTerrainHeightFieldShape(std::span<const f32> heights, u32 resolution,
                                                                   f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                                                   const glm::vec3& scale)
    {
        OLO_PROFILE_FUNCTION();

        // A height field needs at least a 2x2 grid of samples (1 quad) to enclose any
        // surface. Jolt additionally requires (sampleCount / blockSize) >= 2.
        if (resolution < 2)
        {
            OLO_CORE_ERROR("CreateTerrainHeightFieldShape: resolution {0} too small (need >= 2)", resolution);
            return nullptr;
        }
        if (heights.size() != static_cast<sizet>(resolution) * resolution)
        {
            OLO_CORE_ERROR("CreateTerrainHeightFieldShape: height count {0} does not match resolution {1}x{1}",
                           heights.size(), resolution);
            return nullptr;
        }

        // Fail closed on non-finite inputs (a corrupt R32F heightmap, or a NaN/Inf
        // terrain size / entity scale from a script) rather than forwarding them into
        // Jolt's quantization math, which would assert or bake a garbage surface.
        // Scalars first; each height is checked in the copy loop below.
        if (!std::isfinite(worldSizeX) || !std::isfinite(worldSizeZ) || !std::isfinite(heightScale) ||
            !std::isfinite(scale.x) || !std::isfinite(scale.y) || !std::isfinite(scale.z))
        {
            OLO_CORE_ERROR("CreateTerrainHeightFieldShape: non-finite size/scale input (worldSize=({0},{1}) heightScale={2} scale=({3},{4},{5}))",
                           worldSizeX, worldSizeZ, heightScale, scale.x, scale.y, scale.z);
            return nullptr;
        }

        // Jolt stores samples in cache-friendly blocks and requires the sample count to
        // be a multiple of the block size (and at least 2 blocks per edge). Use the
        // default block size of 2 and pad an odd resolution up by one row/column so the
        // count is always even. The pad is a hole (cNoCollisionValue): one cell past the
        // far edges there is no terrain to stand on, and an edge-replicated pad would
        // add a cell-wide strip of invisible collision there (9.8 m on a 10 km, 1025²
        // terrain).
        constexpr JPH::uint kBlockSize = 2;
        const u32 sampleCount = (resolution % kBlockSize == 0) ? resolution : resolution + (kBlockSize - resolution % kBlockSize);

        std::vector<f32> samples(static_cast<sizet>(sampleCount) * sampleCount);
        for (u32 z = 0; z < sampleCount; ++z)
        {
            const u32 srcZ = std::min(z, resolution - 1);
            for (u32 x = 0; x < sampleCount; ++x)
            {
                const u32 srcX = std::min(x, resolution - 1);
                if (x >= resolution || z >= resolution)
                {
                    samples[static_cast<sizet>(z) * sampleCount + x] = JPH::HeightFieldShapeConstants::cNoCollisionValue;
                    continue;
                }
                const f32 h = heights[static_cast<sizet>(srcZ) * resolution + srcX];
                if (!std::isfinite(h))
                {
                    OLO_CORE_ERROR("CreateTerrainHeightFieldShape: non-finite height sample at ({0},{1})", srcX, srcZ);
                    return nullptr;
                }
                // Jolt sample layout matches TerrainData: row-major, index = z*N + x.
                samples[static_cast<sizet>(z) * sampleCount + x] = h;
            }
        }

        // Map a grid sample (x, z) to its local-space position. Jolt computes
        //   pos = offset + scale * (x, sample, z)
        // so to reproduce the terrain mesh (local X in [0,worldSizeX], local Z in
        // [0,worldSizeZ], local Y = sample * heightScale) the per-axis scale is the
        // world span divided by the number of cells (resolution-1), with the entity's
        // own TransformComponent scale baked in (the body then carries only T*R).
        const f32 cells = static_cast<f32>(resolution - 1);
        const JPH::Vec3 joltOffset = JPH::Vec3::sZero();
        const JPH::Vec3 joltScale(
            (worldSizeX / cells) * scale.x,
            heightScale * scale.y,
            (worldSizeZ / cells) * scale.z);

        JPH::HeightFieldShapeSettings settings(samples.data(), joltOffset, joltScale, sampleCount);
        settings.mBlockSize = kBlockSize;

        // Pin the encodable sample range to the FULL normalized [0,1] band rather than
        // letting Jolt derive it from the current samples (issue #469). Jolt quantizes
        // heights into 16 bits over [mMinHeightValue, mMaxHeightValue]; left at the default
        // it fits that window to the initial data, so a body built from a FLAT (or
        // low-relief) field gets a near-zero vertical range and a later
        // HeightFieldShape::SetHeights sculpt edit cannot raise a sample beyond it (the
        // ridge silently clamps back to flat). Terrain heights are normalized [0,1] (world
        // Y = sample * joltScale.Y), so [0,1] is the true encodable band and gives every
        // terrain body headroom to be sculpted across its whole height range. The precision
        // cost for a terrain that only uses a slice of [0,1] is sub-millimetre.
        settings.mMinHeightValue = 0.0f;
        settings.mMaxHeightValue = 1.0f;

        // Pick the sample precision adaptively: target ~2 cm of world-space height error.
        // Samples are normalized [0,1] and multiplied by the Y scale, so the per-sample
        // error budget is (worldError / worldHeightScale). Flat fields need very few bits;
        // tall, detailed terrain gets up to the 16-bit ceiling.
        constexpr f32 kTargetWorldError = 0.02f;
        const f32 worldHeightScale = std::max(std::abs(joltScale.GetY()), 1.0e-3f);
        const f32 sampleError = std::clamp(kTargetWorldError / worldHeightScale, 1.0e-5f, 1.0f);
        const JPH::uint bits = settings.CalculateBitsPerSampleForError(sampleError);
        settings.mBitsPerSample = std::clamp<JPH::uint>(bits, 1, 16);

        JPH::ShapeSettings::ShapeResult result = settings.Create();
        if (result.HasError())
        {
            OLO_CORE_ERROR("CreateTerrainHeightFieldShape: Jolt failed to build height field: {0}", result.GetError().c_str());
            return nullptr;
        }

        return result.Get();
    }

    JPH::Ref<JPH::SoftBodySharedSettings> JoltShapes::CreateClothSharedSettings(
        u32 columns, u32 rows, f32 width, f32 height, f32 totalMass,
        f32 compliance, f32 bendCompliance, ClothAttachment attachment, const glm::mat4& worldTransform)
    {
        OLO_PROFILE_FUNCTION();

        // Clamp the grid so a corrupt/scripted resolution can never explode the particle
        // count (128×128 = 16384 particles is already a heavy cloth). Need >= 2 per axis
        // to form a single quad.
        columns = std::clamp(columns, 2u, 128u);
        rows = std::clamp(rows, 2u, 128u);

        // Fail closed on non-finite authored inputs rather than baking NaNs into Jolt.
        if (!std::isfinite(width) || !std::isfinite(height) || !std::isfinite(totalMass) ||
            !std::isfinite(compliance) || !std::isfinite(bendCompliance))
        {
            OLO_CORE_ERROR("CreateClothSharedSettings: non-finite input (width={0} height={1} mass={2} compliance={3} bend={4})",
                           width, height, totalMass, compliance, bendCompliance);
            return nullptr;
        }
        for (i32 i = 0; i < 4; ++i)
        {
            const glm::vec4& col = worldTransform[i];
            if (!std::isfinite(col.x) || !std::isfinite(col.y) || !std::isfinite(col.z) || !std::isfinite(col.w))
            {
                OLO_CORE_ERROR("CreateClothSharedSettings: non-finite world transform");
                return nullptr;
            }
        }

        const u32 vertexCount = columns * rows;

        // Distribute the total mass evenly over the free particles: per-particle inverse
        // mass = freeCount / totalMass. Pinned particles get inverse mass 0 (immovable).
        // Guard a non-positive mass so we never divide by zero (treat as 1 kg).
        const f32 safeMass = (totalMass > 1.0e-4f) ? totalMass : 1.0f;

        // A particle is pinned when it sits on the attached edge/corner. rows run along
        // local +Z, columns along local +X; row 0 is the "top" (max +Z) edge.
        auto isPinned = [&](u32 col, u32 row) -> bool
        {
            switch (attachment)
            {
                case ClothAttachment::None:
                    return false;
                case ClothAttachment::TopEdge:
                    return row == 0;
                case ClothAttachment::TopCorners:
                    return row == 0 && (col == 0 || col == columns - 1);
                case ClothAttachment::LeftEdge:
                    return col == 0;
            }
            return false;
        };

        u32 freeCount = 0;
        for (u32 row = 0; row < rows; ++row)
            for (u32 col = 0; col < columns; ++col)
                if (!isPinned(col, row))
                    ++freeCount;
        // Per-free-particle inverse mass. If every particle is pinned (degenerate) this
        // is unused, so a fallback of 1 is fine.
        const f32 invMass = (freeCount > 0) ? (static_cast<f32>(freeCount) / safeMass) : 1.0f;

        JPH::Ref<JPH::SoftBodySharedSettings> settings = new JPH::SoftBodySharedSettings();
        settings->mVertices.reserve(vertexCount);

        // Lay the grid out centred on the local origin in the X–Z plane, then bake the
        // entity's world transform into each particle's initial position so the soft body
        // is created directly in world space (the body itself is placed at the origin with
        // identity rotation — see JoltScene::CreateClothBody). Local Z maps to the row.
        const f32 halfW = 0.5f * width;
        const f32 halfH = 0.5f * height;
        const f32 dx = width / static_cast<f32>(columns - 1);
        const f32 dz = height / static_cast<f32>(rows - 1);

        for (u32 row = 0; row < rows; ++row)
        {
            const f32 localZ = -halfH + dz * static_cast<f32>(row);
            for (u32 col = 0; col < columns; ++col)
            {
                const f32 localX = -halfW + dx * static_cast<f32>(col);
                const glm::vec4 world = worldTransform * glm::vec4(localX, 0.0f, localZ, 1.0f);

                JPH::SoftBodySharedSettings::Vertex v;
                v.mPosition = JPH::Float3(world.x, world.y, world.z);
                v.mInvMass = isPinned(col, row) ? 0.0f : invMass;
                settings->mVertices.push_back(v);
            }
        }

        // Two triangles per grid cell. Winding is chosen so the front face normal points
        // up (+Y) for an untransformed grid; the render mesh recomputes smooth normals
        // per frame anyway, this only sets the soft-body face orientation for pressure.
        for (u32 row = 0; row + 1 < rows; ++row)
        {
            for (u32 col = 0; col + 1 < columns; ++col)
            {
                const u32 i0 = row * columns + col;
                const u32 i1 = i0 + 1;
                const u32 i2 = i0 + columns;
                const u32 i3 = i2 + 1;
                settings->AddFace(JPH::SoftBodySharedSettings::Face(i0, i2, i1));
                settings->AddFace(JPH::SoftBodySharedSettings::Face(i1, i2, i3));
            }
        }

        // Auto-generate the stretch/shear/bend constraints from the face topology. A
        // finite bend compliance gives a cloth-like fold; FLT_MAX would disable bending.
        JPH::SoftBodySharedSettings::VertexAttributes attributes;
        attributes.mCompliance = compliance;
        attributes.mShearCompliance = compliance;
        attributes.mBendCompliance = bendCompliance;
        settings->CreateConstraints(&attributes, 1, JPH::SoftBodySharedSettings::EBendType::Distance);
        settings->Optimize();

        return settings;
    }

    ShapeType JoltShapes::GetShapeType(const JPH::Shape* shape)
    {
        if (!shape)
            return ShapeType::Box; // Default

        // Use fast switch on shape type and subtype for better performance
        switch (shape->GetType())
        {
            case JPH::EShapeType::Convex:
            {
                switch (shape->GetSubType())
                {
                    case JPH::EShapeSubType::Box:
                        return ShapeType::Box;
                    case JPH::EShapeSubType::Sphere:
                        return ShapeType::Sphere;
                    case JPH::EShapeSubType::Capsule:
                        return ShapeType::Capsule;
                    case JPH::EShapeSubType::ConvexHull:
                        return ShapeType::ConvexMesh;
                    default:
                        OLO_CORE_WARN("GetShapeType: Unknown convex shape subtype {0}, defaulting to Box", (i32)shape->GetSubType());
                        return ShapeType::Box; // Default for other convex shapes
                }
            }
            case JPH::EShapeType::Compound:
            {
                switch (shape->GetSubType())
                {
                    case JPH::EShapeSubType::StaticCompound:
                        return ShapeType::CompoundShape;
                    case JPH::EShapeSubType::MutableCompound:
                        return ShapeType::MutableCompoundShape;
                    default:
                        OLO_CORE_WARN("GetShapeType: Unknown compound shape subtype {0}, defaulting to CompoundShape", (i32)shape->GetSubType());
                        return ShapeType::CompoundShape; // Default for compound shapes
                }
            }
            case JPH::EShapeType::Mesh:
                return ShapeType::TriangleMesh;
            case JPH::EShapeType::Decorated:
            {
                // Handle decorated shapes by unwrapping the inner shape
                switch (shape->GetSubType())
                {
                    case JPH::EShapeSubType::Scaled:
                    {
// Type guaranteed by switch - use static_cast for performance
#ifdef OLO_DEBUG
                        // Debug-time safety check
                        OLO_CORE_ASSERT(dynamic_cast<const JPH::ScaledShape*>(shape) != nullptr,
                                        "GetShapeType: Switch guaranteed ScaledShape but dynamic_cast failed");
#endif
                        const JPH::ScaledShape* scaledShape = static_cast<const JPH::ScaledShape*>(shape);
                        if (scaledShape->GetInnerShape())
                        {
                            // Recursively determine the inner shape type
                            return GetShapeType(scaledShape->GetInnerShape());
                        }
                        else
                        {
                            OLO_CORE_WARN("GetShapeType: ScaledShape has no inner shape, defaulting to Box");
                            return ShapeType::Box;
                        }
                    }
                    case JPH::EShapeSubType::RotatedTranslated:
                    {
                        // A lone collider placed at its offset (PlaceLoneShape): the
                        // type is the primitive's.
                        const auto* placed = static_cast<const JPH::RotatedTranslatedShape*>(shape);
                        if (placed->GetInnerShape())
                        {
                            return GetShapeType(placed->GetInnerShape());
                        }
                        OLO_CORE_WARN("GetShapeType: RotatedTranslatedShape has no inner shape, defaulting to Box");
                        return ShapeType::Box;
                    }
                    default:
                    {
// Handle other decorated shape subtypes - type guaranteed to be DecoratedShape by outer switch
#ifdef OLO_DEBUG
                        // Debug-time safety check
                        OLO_CORE_ASSERT(dynamic_cast<const JPH::DecoratedShape*>(shape) != nullptr,
                                        "GetShapeType: Switch guaranteed DecoratedShape but dynamic_cast failed");
#endif
                        const JPH::DecoratedShape* decoratedShape = static_cast<const JPH::DecoratedShape*>(shape);
                        if (decoratedShape->GetInnerShape())
                        {
                            OLO_CORE_WARN("GetShapeType: Unknown decorated shape subtype {0}, unwrapping inner shape", (i32)shape->GetSubType());
                            return GetShapeType(decoratedShape->GetInnerShape());
                        }
                        else
                        {
                            OLO_CORE_WARN("GetShapeType: Decorated shape subtype {0} has no inner shape, defaulting to Box", (i32)shape->GetSubType());
                            return ShapeType::Box;
                        }
                    }
                }
            }
            case JPH::EShapeType::HeightField:
                return ShapeType::HeightField;
            case JPH::EShapeType::SoftBody:
                // Cloth / soft-body geometry (issue #460). A soft body carries a
                // JPH::SoftBodyShape; report it as such instead of defaulting to Box.
                return ShapeType::SoftBody;
            case JPH::EShapeType::User1:
            case JPH::EShapeType::User2:
            case JPH::EShapeType::User3:
            case JPH::EShapeType::User4:
                OLO_CORE_WARN("GetShapeType: User-defined shape type {0} not supported, defaulting to Box", (i32)shape->GetType());
                return ShapeType::Box;
            case JPH::EShapeType::Plane:
                OLO_CORE_WARN("GetShapeType: Plane shape type {0} not supported, defaulting to Box", (i32)shape->GetType());
                return ShapeType::Box;
            case JPH::EShapeType::Empty:
                OLO_CORE_WARN("GetShapeType: Empty shape type {0} not supported, defaulting to Box", (i32)shape->GetType());
                return ShapeType::Box;
            default:
                OLO_CORE_WARN("GetShapeType: Unknown shape type {0}, defaulting to Box", (i32)shape->GetType());
                return ShapeType::Box; // Default fallback
        }
    }

    const char* JoltShapes::GetShapeTypeName(const JPH::Shape* shape)
    {
        return ShapeTypeToString(GetShapeType(shape));
    }

    // Private helper implementations

    MeshMassProperties JoltShapes::ComputeTriangleMeshMassProperties(std::span<const Vertex> vertices,
                                                                     std::span<const u32> indices,
                                                                     const glm::vec3& scale)
    {
        OLO_PROFILE_FUNCTION();

        MeshMassProperties result;

        // Need at least one full triangle.  Indices that aren't a multiple of 3
        // mean a malformed mesh — drop the trailing partial triangle silently.
        const sizet triangleCount = indices.size() / 3;
        if (vertices.empty() || triangleCount == 0)
        {
            return result;
        }

        const u32 vertexCount = static_cast<u32>(vertices.size());

        // Accumulate in double precision: a typical engine mesh has thousands of
        // small contributions, and the dot/cross products can have wildly varying
        // magnitudes once translation pushes the mesh away from the origin.
        // Single-precision accumulation visibly drifts on large meshes.
        f64 volumeAccumulator = 0.0;
        glm::dvec3 centroidAccumulator{ 0.0 };

        for (sizet t = 0; t < triangleCount; ++t)
        {
            const u32 i0 = indices[t * 3 + 0];
            const u32 i1 = indices[t * 3 + 1];
            const u32 i2 = indices[t * 3 + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
            {
                // Bad index — skip the triangle so we don't blow up on cooked
                // meshes that pass through here with stale data.
                continue;
            }

            const glm::dvec3 v0(vertices[i0].Position);
            const glm::dvec3 v1(vertices[i1].Position);
            const glm::dvec3 v2(vertices[i2].Position);

            // Signed volume of the tetrahedron (origin, v0, v1, v2) is
            //   (1/6) * v0 . (v1 x v2)
            // and its centroid (uniform density) is (v0 + v1 + v2) / 4
            // because the fourth vertex is at the origin.
            const f64 signedVolume6 = glm::dot(v0, glm::cross(v1, v2));
            const glm::dvec3 centroid4 = v0 + v1 + v2;

            volumeAccumulator += signedVolume6;
            centroidAccumulator += signedVolume6 * centroid4;
        }

        // Divide out the per-tetrahedron normalisers we left out of the loop
        // (1/6 for volume, 1/4 for tetrahedron centroid) in one shot.
        const f64 signedVolume = volumeAccumulator * (1.0 / 6.0);
        if (!std::isfinite(signedVolume) || std::abs(signedVolume) < 1e-12)
        {
            // Mesh isn't watertight, has self-cancelling triangles, or overflowed:
            // give the caller a fallback signal instead of returning bogus data.
            return result;
        }

        // Centroid is integral / volume.  The 1/4 factor and the 1/6 factor on
        // signedVolume cancel into a single 1/4 ÷ 6 -> 1/24 because both numerator
        // and denominator carried the unnormalised forms.  Rewriting:
        //   centroid = (sum(signedVolume6 * centroid4)) / (4 * sum(signedVolume6))
        const glm::dvec3 centroidLocal = centroidAccumulator / (4.0 * volumeAccumulator);

        // Apply the requested local-space scale.  Volume scales by |det(diag(scale))|;
        // an axis with negative scale mirrors the geometry but should not flip the
        // physical (positive) volume.
        const f64 sx = static_cast<f64>(scale.x);
        const f64 sy = static_cast<f64>(scale.y);
        const f64 sz = static_cast<f64>(scale.z);
        const f64 scaledVolume = std::abs(signedVolume) * std::abs(sx * sy * sz);
        const glm::dvec3 scaledCentroid{ centroidLocal.x * sx,
                                         centroidLocal.y * sy,
                                         centroidLocal.z * sz };

        if (!std::isfinite(scaledVolume) || scaledVolume <= 0.0)
        {
            return result;
        }

        result.Volume = static_cast<f32>(scaledVolume);
        result.Centroid = glm::vec3(scaledCentroid);
        // The f64→f32 narrowing for Volume can overflow to +inf even when scaledVolume
        // is a finite double (e.g. extreme scale on a large mesh), so re-validate after
        // the cast — not only on the centroid components.
        result.IsValid = std::isfinite(result.Volume) &&
                         std::isfinite(result.Centroid.x) &&
                         std::isfinite(result.Centroid.y) &&
                         std::isfinite(result.Centroid.z);
        if (!result.IsValid)
        {
            // Guard against inf/NaN sneaking through if vertex data was poisoned
            // or the cast overflowed.
            result.Volume = 0.0f;
            result.Centroid = glm::vec3(0.0f);
        }
        return result;
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateBoxShapeInternal(const glm::vec3& halfExtents)
    {
        JPH::Vec3 joltHalfExtents = JoltUtils::ToJoltVector(halfExtents);
        return new JPH::BoxShape(joltHalfExtents);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateSphereShapeInternal(f32 radius)
    {
        return new JPH::SphereShape(radius);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateCapsuleShapeInternal(f32 radius, f32 halfHeight)
    {
        return new JPH::CapsuleShape(halfHeight, radius);
    }

    // Static helper function to extract common mesh shape creation logic
    JPH::Ref<JPH::Shape> JoltShapes::CreateMeshShapeFromCachedData(AssetHandle meshAsset, const SubmeshColliderData& submeshData, const glm::vec3& scale, const std::string& shapeTypeName)
    {
        // Check if collider data exists
        if (submeshData.m_ColliderData.empty())
        {
            OLO_CORE_ERROR("No {} collider data available for asset {}", shapeTypeName, meshAsset);
            return nullptr;
        }

        // Create buffer from the collider data
        Buffer buffer;
        try
        {
            buffer = Buffer::Copy(std::span<const u8>(submeshData.m_ColliderData.data(), submeshData.m_ColliderData.size()));
        }
        catch (const std::length_error& e)
        {
            OLO_CORE_ERROR("Failed to copy {} collider data for asset {}: {}", shapeTypeName, meshAsset, e.what());
            return nullptr;
        }

        // Try to deserialize the shape
        JPH::Ref<JPH::Shape> shape = JoltBinaryStreamUtils::DeserializeShapeFromBuffer(buffer);

        // Clean up buffer
        buffer.Release();

        if (shape)
        {
            OLO_CORE_TRACE("Successfully deserialized {} shape for asset {}", shapeTypeName, meshAsset);

            // Check if scaling is needed
            if (scale != glm::vec3(1.0f))
            {
                // Convert glm scale to Jolt Vec3 and create scaled shape
                JPH::Vec3 joltScale = JoltUtils::ToJoltVector(scale);
                return new JPH::ScaledShape(shape, joltScale);
            }

            return shape;
        }

        OLO_CORE_WARN("{} shape deserialization failed for asset {}, falling back to placeholder", shapeTypeName, meshAsset);

        // Return a placeholder box shape
        // Convert scale to half-extents since CreateBoxShapeInternal expects half-extents, not full scale
        glm::vec3 halfExtents = scale * 0.5f;
        return CreateBoxShapeInternal(halfExtents);
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateMeshShapeInternal(AssetHandle meshAsset, bool useComplexAsSimple, const glm::vec3& scale)
    {
        // Get the mesh collider cache instance
        auto& cache = MeshColliderCache::GetInstance();

        // Get the asset reference
        auto meshColliderAsset = AssetManager::GetAsset<MeshColliderAsset>(meshAsset);
        if (!meshColliderAsset)
        {
            OLO_CORE_ERROR("Failed to get MeshColliderAsset for handle {0}", meshAsset);
            return nullptr;
        }

        // Try to get cached mesh data
        auto cachedDataOpt = cache.GetMeshData(meshColliderAsset);
        if (!cachedDataOpt.has_value())
        {
            OLO_CORE_ERROR("Failed to get valid cached mesh data for asset {0}", meshAsset);
            return nullptr;
        }

        const auto& cachedData = cachedDataOpt.value();

        // Choose between simple (convex) and complex (triangle) based on usage
        const MeshColliderData* meshData = nullptr;
        if (useComplexAsSimple || cachedData.m_ComplexColliderData.m_Submeshes.empty())
        {
            // Use convex shape for dynamic bodies or if no complex data
            if (cachedData.m_SimpleColliderData.m_Submeshes.empty())
            {
                OLO_CORE_ERROR("No simple (convex) mesh data available for asset {0}", meshAsset);
                return nullptr;
            }
            meshData = &cachedData.m_SimpleColliderData;
        }
        else
        {
            // Use triangle mesh for static bodies
            meshData = &cachedData.m_ComplexColliderData;
        }

        // For now, just use the first submesh - could be extended to support multiple submeshes
        if (meshData->m_Submeshes.empty())
        {
            OLO_CORE_ERROR("No submesh data available for asset {0}", meshAsset);
            return nullptr;
        }

        // Use the helper to create the shape from the first submesh
        const auto& colliderSubmesh = meshData->m_Submeshes[0];
        return CreateMeshShapeFromCachedData(meshAsset, colliderSubmesh, scale, "mesh");
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateConvexMeshShapeInternal(AssetHandle meshAsset, f32 convexRadius, const glm::vec3& scale)
    {
        (void)convexRadius; // Suppress unused parameter warning

        // Get the mesh collider cache instance
        auto& cache = MeshColliderCache::GetInstance();

        // Get the asset reference
        auto meshColliderAsset = AssetManager::GetAsset<MeshColliderAsset>(meshAsset);
        if (!meshColliderAsset)
        {
            OLO_CORE_ERROR("Failed to get MeshColliderAsset for handle {0}", meshAsset);
            return nullptr;
        }

        // Try to get cached mesh data
        auto cachedDataOpt = cache.GetMeshData(meshColliderAsset);
        if (!cachedDataOpt.has_value())
        {
            OLO_CORE_ERROR("Failed to get valid convex mesh data for asset {0}", meshAsset);
            return nullptr;
        }

        const auto& cachedData = cachedDataOpt.value();
        if (cachedData.m_SimpleColliderData.m_Submeshes.empty())
        {
            OLO_CORE_ERROR("Failed to get valid convex mesh data for asset {0}", meshAsset);
            return nullptr;
        }

        // For now, just use the first submesh
        const auto& submesh = cachedData.m_SimpleColliderData.m_Submeshes[0];

        // Use the helper to create the shape from the submesh
        return CreateMeshShapeFromCachedData(meshAsset, submesh, scale, "convex mesh");
    }

    JPH::Ref<JPH::Shape> JoltShapes::CreateTriangleMeshShapeInternal(AssetHandle meshAsset, const glm::vec3& scale)
    {
        // Get the mesh collider cache instance
        auto& cache = MeshColliderCache::GetInstance();

        // Get the asset reference
        auto meshColliderAsset = AssetManager::GetAsset<MeshColliderAsset>(meshAsset);
        if (!meshColliderAsset)
        {
            OLO_CORE_ERROR("Failed to get MeshColliderAsset for handle {0}", meshAsset);
            return nullptr;
        }

        // Try to get cached mesh data
        auto cachedDataOpt = cache.GetMeshData(meshColliderAsset);
        if (!cachedDataOpt.has_value())
        {
            OLO_CORE_ERROR("Failed to get valid triangle mesh data for asset {0}", meshAsset);
            return nullptr;
        }

        const auto& cachedData = cachedDataOpt.value();
        if (cachedData.m_ComplexColliderData.m_Submeshes.empty())
        {
            OLO_CORE_ERROR("Failed to get valid triangle mesh data for asset {0}", meshAsset);
            return nullptr;
        }

        // For now, just use the first submesh
        const auto& submesh = cachedData.m_ComplexColliderData.m_Submeshes[0];

        // Use the helper to create the shape from the submesh
        return CreateMeshShapeFromCachedData(meshAsset, submesh, scale, "triangle mesh");
    }

    bool JoltShapes::ValidateBoxDimensions(const glm::vec3& halfExtents)
    {
        return halfExtents.x >= s_MinShapeSize && halfExtents.x <= s_MaxShapeSize &&
               halfExtents.y >= s_MinShapeSize && halfExtents.y <= s_MaxShapeSize &&
               halfExtents.z >= s_MinShapeSize && halfExtents.z <= s_MaxShapeSize;
    }

    bool JoltShapes::ValidateSphereDimensions(f32 radius)
    {
        return radius >= s_MinShapeSize && radius <= s_MaxShapeSize;
    }

    bool JoltShapes::ValidateCapsuleDimensions(f32 radius, f32 halfHeight)
    {
        return radius >= s_MinShapeSize && radius <= s_MaxShapeSize &&
               halfHeight >= s_MinShapeSize && halfHeight <= s_MaxShapeSize &&
               halfHeight >= radius; // Capsule half-height must be at least as large as radius
    }

    bool JoltShapes::ValidateMeshAsset(AssetHandle meshAsset)
    {
        if (meshAsset == 0)
        {
            OLO_CORE_ERROR("Invalid mesh asset handle: 0");
            return false;
        }

        // Check if the asset exists in the asset manager
        if (!AssetManager::IsAssetHandleValid(meshAsset))
        {
            OLO_CORE_ERROR("Mesh asset handle {0} is not valid", meshAsset);
            return false;
        }

        // Additional validation could be added here to check asset type
        return true;
    }

    glm::vec3 JoltShapes::ApplyScaleToBoxExtents(const glm::vec3& halfExtents, const glm::vec3& scale)
    {
        return halfExtents * glm::abs(scale); // Take absolute value to handle negative scales
    }

    f32 JoltShapes::ApplyScaleToSphereRadius(f32 radius, const glm::vec3& scale)
    {
        // For sphere, use the maximum component of the scale
        return radius * glm::max(glm::max(glm::abs(scale.x), glm::abs(scale.y)), glm::abs(scale.z));
    }

    std::pair<f32, f32> JoltShapes::ApplyScaleToCapsule(f32 radius, f32 halfHeight, const glm::vec3& scale)
    {
        // For capsule, radius is affected by X and Z, height by Y
        f32 radiusScale = glm::max(glm::abs(scale.x), glm::abs(scale.z));
        f32 heightScale = glm::abs(scale.y);

        f32 scaledRadius = radius * radiusScale;
        f32 scaledHalfHeight = halfHeight * heightScale;

        // Ensure half-height is at least as large as radius
        if (scaledHalfHeight < scaledRadius)
            scaledHalfHeight = scaledRadius;

        return { scaledRadius, scaledHalfHeight };
    }

    JPH::Ref<JPH::Shape> JoltShapes::GetOrCreatePersistentCachedShape(const std::string& cacheKey, std::function<JPH::Ref<JPH::Shape>()> createFunc)
    {
        // First check in-memory cache with shared lock
        {
            TSharedLock<FSharedMutex> readLock(s_ShapeCacheMutex);
            auto it = s_ShapeCache.find(cacheKey);
            if (it != s_ShapeCache.end())
            {
                return it->second;
            }
        }

        // Try to load from persistent cache (outside lock)
        JPH::Ref<JPH::Shape> persistentShape;
        if (s_PersistentCacheEnabled.load(std::memory_order_relaxed))
        {
            persistentShape = LoadShapeFromCache(cacheKey);
            if (persistentShape)
            {
                // Insert loaded shape with unique lock
                TUniqueLock<FSharedMutex> writeLock(s_ShapeCacheMutex);
                // Check again in case another thread inserted while we were loading
                if (auto it = s_ShapeCache.find(cacheKey); it != s_ShapeCache.end())
                {
                    return it->second; // Another thread beat us to it
                }
                s_ShapeCache[cacheKey] = persistentShape;
                return persistentShape;
            }
        }

        // Create new shape (outside lock to avoid holding during creation)
        auto shape = createFunc();
        if (shape)
        {
            // Insert with unique lock
            {
                TUniqueLock<FSharedMutex> writeLock(s_ShapeCacheMutex);
                // Check again in case another thread inserted while we were creating
                if (auto it = s_ShapeCache.find(cacheKey); it != s_ShapeCache.end())
                {
                    return it->second; // Another thread beat us to it
                }
                s_ShapeCache[cacheKey] = shape;
            }

            // Save to persistent cache (outside lock)
            if (s_PersistentCacheEnabled.load(std::memory_order_relaxed))
            {
                SaveShapeToCache(cacheKey, shape);
            }
        }

        return shape;
    }

    bool JoltShapes::SaveShapeToCache(const std::string& cacheKey, const JPH::Shape* shape)
    {
        if (!s_PersistentCacheEnabled.load(std::memory_order_relaxed) || !shape)
            return false;

        try
        {
            // Create cache file path
            std::filesystem::path cacheFilePath = GetPersistentCacheDirectory() / (cacheKey + ".jsc"); // Jolt Shape Cache

            // Serialize shape to buffer
            Buffer buffer = JoltBinaryStreamUtils::SerializeShapeToBuffer(shape);
            if (!buffer.Data || buffer.Size == 0)
            {
                OLO_CORE_ERROR("JoltShapes::SaveShapeToCache: Failed to serialize shape for key: {}", cacheKey);
                return false;
            }

            // Durable: the bytes reach the disk before the rename, so a crash cannot
            // leave a cache entry that exists (and is therefore trusted) but is empty.
            const bool written = FileSystem::WriteFileAtomically(
                cacheFilePath, std::span<const u8>(buffer.Data, buffer.Size),
                { .CreateParentDirectories = true, .Durable = true });
            buffer.Release();
            return written;
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("JoltShapes::SaveShapeToCache: Exception: {}", e.what());
            return false;
        }
    }

    JPH::Ref<JPH::Shape> JoltShapes::LoadShapeFromCache(const std::string& cacheKey)
    {
        if (!s_PersistentCacheEnabled.load(std::memory_order_relaxed))
            return nullptr;

        try
        {
            // Create cache file path
            std::filesystem::path cacheFilePath = GetPersistentCacheDirectory() / (cacheKey + ".jsc");

            if (!std::filesystem::exists(cacheFilePath))
            {
                return nullptr; // No cached version exists
            }

            // Read file into buffer
            std::ifstream file(cacheFilePath, std::ios::binary | std::ios::ate);
            if (!file.is_open())
            {
                return nullptr;
            }

            std::streamsize size = file.tellg();
            file.seekg(0, std::ios::beg);

            // Validate file size before casting to u64
            if (size < 0)
            {
                OLO_CORE_ERROR("JoltShapes::LoadShapeFromCache: Invalid file size {} for cache file: {}", size, cacheFilePath.string());
                return nullptr;
            }

            // Check if size exceeds u64 maximum (unlikely but safe)
            if (static_cast<u64>(size) > std::numeric_limits<u64>::max())
            {
                OLO_CORE_ERROR("JoltShapes::LoadShapeFromCache: File size {} exceeds maximum supported size for cache file: {}", size, cacheFilePath.string());
                return nullptr;
            }

            Buffer buffer(static_cast<u64>(size));
            if (!file.read(reinterpret_cast<char*>(buffer.Data), size))
            {
                buffer.Release();
                return nullptr;
            }
            file.close();

            // Deserialize shape from buffer
            JPH::Ref<JPH::Shape> shape = JoltBinaryStreamUtils::DeserializeShapeFromBuffer(buffer);
            buffer.Release();

            if (!shape)
            {
                OLO_CORE_WARN("JoltShapes::LoadShapeFromCache: Failed to deserialize shape for key: {}", cacheKey);
                // Delete corrupted cache file
                std::filesystem::remove(cacheFilePath);
            }

            return shape;
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("JoltShapes::LoadShapeFromCache: Exception: {}", e.what());
            return nullptr;
        }
    }

    void JoltShapes::ClearPersistentCache()
    {
        if (!s_PersistentCacheEnabled.load(std::memory_order_relaxed))
            return;

        try
        {
            if (std::filesystem::path cacheDir = GetPersistentCacheDirectory(); std::filesystem::exists(cacheDir))
            {
                for (const auto& entry : std::filesystem::directory_iterator(cacheDir))
                {
                    if (entry.path().extension() == ".jsc")
                    {
                        std::filesystem::remove(entry.path());
                    }
                }
            }
            OLO_CORE_INFO("Cleared JoltShapes persistent cache");
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("JoltShapes::ClearPersistentCache: Exception: {}", e.what());
        }
    }

} // namespace OloEngine
