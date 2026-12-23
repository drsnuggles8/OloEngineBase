#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdRayTiers.h"

#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Renderer3D.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        [[nodiscard]] f32 ClipPhase(f32 cycles, bool loop)
        {
            if (!std::isfinite(cycles))
                return 0.0f;
            return loop ? cycles - std::floor(cycles) : std::clamp(cycles, 0.0f, 1.0f);
        }
    } // namespace

    void CrowdRayTiers::Clear()
    {
        m_Casters.Reset();
        m_ProxyIndices.Reset();
    }

    void CrowdRayTiers::Update(const Input& input, const CrowdAnimationComponent& settings)
    {
        if (!Renderer3D::WantsRayTracingRecords())
        {
            Clear();
            return;
        }
        const auto& lodView = Renderer3D::GetLODViewParams();
        const auto& projection = Renderer3D::GetCullProjectionMatrix();
        const bool ortho = std::abs(projection[3][3] - 1.0f) < 1.0e-5f;
        const f32 pixelScale = lodView.ScreenHeight * std::abs(projection[1][1]);
        const auto members = input.Members;
        std::unordered_map<u64, CrowdLod> previousTiers;
        const bool orderChanged = !input.Reset && (m_Casters.Num() != static_cast<i32>(members.size()) ||
                                                   !std::equal(m_Casters.begin(), m_Casters.end(), members.begin(),
                                                               [](const Caster& caster, const InstanceData& member)
                                                               { return caster.ID == member.StableID; }));
        if (orderChanged)
            for (const auto& caster : m_Casters)
                previousTiers.emplace(caster.ID, caster.Tier);
        m_ProxyIndices.SetNum(static_cast<i32>(members.size()), EAllowShrinking::No);
        m_Casters.SetNum(static_cast<i32>(members.size()), EAllowShrinking::No);
        for (i32 i = 0; i < static_cast<i32>(members.size()); ++i)
        {
            const auto& member = members[static_cast<sizet>(i)];
            auto& caster = m_Casters[i];
            auto lastTier = !input.Reset && caster.ID == member.StableID ? caster.Tier : CrowdLod::Unseen;
            if (orderChanged)
            {
                const auto prior = previousTiers.find(member.StableID);
                lastTier = prior == previousTiers.end() ? CrowdLod::Unseen : prior->second;
            }
            const glm::vec3 center = member.Transform * glm::vec4(glm::vec3(input.Sphere), 1.0f);
            const f32 scale = std::max({ glm::length(glm::vec3(member.Transform[0])), glm::length(glm::vec3(member.Transform[1])), glm::length(glm::vec3(member.Transform[2])) });
            const f32 distance = ortho ? 1.0f : std::max(glm::length(center - lodView.ViewPosition), 0.001f);
            const f32 pixels = input.Sphere.w * scale * pixelScale / distance;
            const f32 offset = std::isfinite(member.Custom) ? member.Custom : 0.0f;
            const f32 phase = ClipPhase(input.Clock + offset, input.Loop);
            caster.ID = member.StableID;
            caster.Tier = SelectCrowdLod(pixels, lastTier, settings.m_NearPixels, settings.m_FarPixels, settings.m_Hysteresis);
            const u32 pose = std::min(static_cast<u32>(phase * CrowdCoarseIntervals), CrowdCoarseIntervals);
            const sizet index = member.CrowdPose.w < input.ClipOfIndex.size() ? member.CrowdPose.w : 0u;
            const u32 clip = input.ClipOfIndex.empty() ? 0u : input.ClipOfIndex[index];
            m_ProxyIndices[i] = clip * CrowdProxyCount + (caster.Tier == CrowdLod::Far ? CrowdCoarseIntervals + 1u : 0u) + pose;
        }
    }
} // namespace OloEngine
