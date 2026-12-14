#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Vertex.h"

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <span>
#include <unordered_map>

namespace OloEngine
{
    class MeshSource;
    class VertexArray;
    struct LODViewParams;

    // One rigid, opaque section of an already selected LOD. The renderer
    // draws absolute indices into the source vertex array, even for section N.
    struct FarFieldSection
    {
        std::span<const Vertex> Vertices;
        std::span<const u32> Indices;
    };

    // An HLOD retains each section's original model space. The high bits of a
    // vertex index address the corresponding transform, normal, previous pose,
    // tint, material link and picking ID in the ordinary instance stream.
    struct FarFieldGeometry
    {
        TArray<Vertex> Vertices;
        TArray<u32> Indices;
        u32 VertexShift = 0;
    };

    [[nodiscard]] FarFieldGeometry MergeFarFieldSections(std::span<const FarFieldSection> sections, u32 byteBudget);

    struct FarFieldCandidate
    {
        Ref<MeshSource> Source;
        glm::ivec2 Cell;
    };

    template<>
    struct TIsTriviallyRelocatable<FarFieldCandidate>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<Ref<MeshSource>> && TIsTriviallyRelocatable_V<glm::ivec2>;
    };

    // Per scene pass (one view). A cluster is a draw per material per spatial
    // cell, combining different meshes only when it saves draws over instancing.
    // Shadows, ray tracing and GI still consume their original scene records.
    class FarFieldHLOD
    {
      public:
        void BeginView(const CommandBucketConfig& config);
        void Clear();
        [[nodiscard]] i32 Stage(const Ref<MeshSource>& source, const glm::mat4& model, const LODViewParams& view);
        void Merge(CommandBucket::InstanceGroupMap& groups, std::span<const CommandPacket* const> packets, u32 maxInstances);

      private:
        struct Range
        {
            RHI::ResourceHandle Array;
            u32 First;
            u32 Count;
            auto operator==(const Range&) const -> bool = default;
        };

        struct Cluster
        {
            TArray<Range> Ranges;
            Ref<VertexArray> Proxy;
            u32 IndexCount = 0;
            u32 VertexShift = 0;
            u32 Bytes = 0;
            u32 RejectedBudget = 0;
            bool Used = false;
        };

        [[nodiscard]] const Cluster* Resolve(std::span<const CommandPacket* const> packets, const TArray64<sizet>& members);

        TArray<FarFieldCandidate> m_Candidates;
        std::unordered_map<u64, Cluster> m_Cache;
        u32 m_Bytes = 0;
        bool m_Enabled = false;
    };
} // namespace OloEngine
