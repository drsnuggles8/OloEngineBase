#pragma once

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Crowd/CrowdBodyCull.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/Crowd/CrowdRayTiers.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"

#include <array>
#include <limits>
#include <span>
#include <unordered_map>

#include <glm/glm.hpp>

namespace OloEngine
{
    // One clip a body has played. The poses belong to the store; the tables of
    // posed vertices, mid and far, are the body's own.
    struct CrowdClipUse
    {
        Ref<AnimationClip> Source;
        i32 Stored = CrowdPoseStore::kNone; // kNone for a clip the store cannot hold
        std::array<u64, 2> Tables{};        // CrowdStoreBuffer names, zero for none
        std::array<bool, 2> NoTable{};      // the tier's vertices cannot be tabled
        std::array<u64, 2> Refused{};       // the last frame a table found no room, plus one
        std::array<bool, 2> RefusedFull{};  // and whether it was for good
        // One of the ray proxies cannot be made, so while something traces rays
        // the clip's members are drawn one by one, with records of their own.
        bool NoRayProxies = false;
        glm::vec4 Sphere{ 0.0f };           // contains the body in every frame
        u64 LastFrame = 0;
    };

    template<>
    struct TIsTriviallyRelocatable<CrowdClipUse>
    {
        using Record = CrowdClipUse;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Source)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Stored)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Tables)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::NoTable)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Refused)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RefusedFull)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::NoRayProxies)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Sphere)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastFrame)>;
    };

    // One crowd owner's body: its three tiers of geometry, the clips it has
    // played, its clock, and per view the cull's buffers. All members draw in
    // one batch, and a member's clip is data of the member (#1928).
    class CrowdBody
    {
      public:
        struct View
        {
            Ref<CrowdBodyCull> Cull;
            Ref<CrowdShadowCaster> Shadow;
            CrowdRayTiers Rays;
            u64 LastFrame = std::numeric_limits<u64>::max();
            bool Drew = false; // this frame's cull has counts to read back
        };
        // Vertex tables this frame had no room for.
        struct TableNeed
        {
            u32 Missing = 0; // tiers of used clips that draw from the bones for want of room
            bool Full = false;
        };

        [[nodiscard]] bool Init(const Ref<MeshSource>& source, const Ref<Skeleton>& rig);
        [[nodiscard]] bool IsFor(const Ref<MeshSource>& source, const Ref<Skeleton>& rig) const
        {
            return m_Tiers[0].Source == source && m_Rig == rig;
        }
        // Gives the clips and tables back. Call it before the body goes.
        void Release(CrowdPoseStore& poses, CrowdStoreBuffer& store);

        // First call of a physical frame: advances the clock.
        void BeginFrame(const AnimationStateComponent& animation);
        void EndHistory() // the next frame starts without a previous pose
        {
            m_Serial = std::numeric_limits<u64>::max();
        }

        // The index of `clip` among the body's clips, with its poses on the GPU;
        // -1 for one that has to be drawn individually. `fresh` counts a clip
        // the body had not played before. While something traces rays it makes
        // the clip's ray proxies too.
        [[nodiscard]] i32 UseClip(const Ref<AnimationClip>& clip, CrowdPoseStore& poses, CrowdStoreBuffer& store, bool& fresh);
        // The clips as this frame's cull reads them. Makes the missing vertex
        // tables of clips in use.
        [[nodiscard]] TableNeed PrepareClips(const CrowdPoseStore& poses, CrowdStoreBuffer& store, TArray<CrowdBodyClip>& out);

        // The rigid posed copies rays hit: CrowdProxyCount per clip, all or none
        // of them. UseClip makes them the first time something traces the clip,
        // and they are dropped when nothing has for a while.
        [[nodiscard]] std::span<const Ref<MeshSource>> RayProxies();
        void DropIdleRayProxies(u64 frame, u64 retainFrames);

        [[nodiscard]] View& ViewFor(u64 id)
        {
            return m_Views[id];
        }
        [[nodiscard]] std::unordered_map<u64, View>& Views()
        {
            return m_Views;
        }
        [[nodiscard]] const std::unordered_map<u64, View>& Views() const
        {
            return m_Views;
        }
        [[nodiscard]] const CrowdSurface& Tier(u32 tier) const
        {
            return m_Tiers[tier];
        }
        [[nodiscard]] const TArray<CrowdClipUse>& Clips() const
        {
            return m_Clips;
        }
        [[nodiscard]] glm::vec4 RestSphere() const
        {
            return m_Bounds.RestSphere();
        }
        [[nodiscard]] u32 BoneCount() const
        {
            return m_BoneCount;
        }
        [[nodiscard]] f32 Clock() const // cycles
        {
            return m_Clock;
        }
        [[nodiscard]] f32 PreviousClock() const
        {
            return m_PreviousClock;
        }
        [[nodiscard]] bool IsDiscontinuous() const
        {
            return m_Discontinuous;
        }
        [[nodiscard]] u64 Serial() const
        {
            return m_Serial;
        }

        u32 MemberCount = 0; // this frame's batched members

      private:
        // False when the clip cannot be traced.
        [[nodiscard]] bool MakeRayProxies(i32 index, const CrowdStoredClip& stored);

        Ref<Skeleton> m_Rig;
        std::array<CrowdSurface, 3> m_Tiers;
        CrowdPoseBounds m_Bounds;
        u32 m_BoneCount = 0;
        TArray<CrowdClipUse> m_Clips; // only ever grows: a view's history names clips by index
        TArray<Ref<MeshSource>> m_RayProxies;
        u64 m_RayProxiesUsed = 0;
        std::unordered_map<u64, View> m_Views;
        u64 m_Serial = std::numeric_limits<u64>::max();
        f32 m_Clock = 0.0f;
        f32 m_PreviousClock = 0.0f;
        bool m_Discontinuous = true;
    };
} // namespace OloEngine
