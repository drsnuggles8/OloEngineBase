#pragma once

// Rigs, clips and bodies for the tests of the crowd's pose store: its CPU side
// (CrowdPoseStoreTest) and its decoder in the shaders (CrowdStoreShaderTest).

#include "OloEngine/Animation/AnimationClip.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Renderer/Crowd/CrowdClip.h"
#include "OloEngine/Renderer/MeshSource.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <string>
#include <utility>

namespace OloEngine::Tests::CrowdFixtures
{
    // Five bones in a chain, so a frame takes two records, each with a
    // rotation and a translation of its own.
    inline Ref<Skeleton> MakeChain(f32 bindLength = 0.4f)
    {
        constexpr u32 bones = 5;
        auto rig = Ref<Skeleton>::Create(bones);
        for (u32 bone = 0; bone < bones; ++bone)
        {
            rig->m_BoneNames[bone] = "bone" + std::to_string(bone);
            rig->m_ParentIndices[bone] = static_cast<int>(bone) - 1;
            rig->m_LocalTransforms[bone] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, bindLength, 0.0f));
            rig->m_GlobalTransforms[bone] = bone == 0u ? rig->m_LocalTransforms[0] : rig->m_GlobalTransforms[bone - 1u] * rig->m_LocalTransforms[bone];
        }
        rig->SetBindPose();
        return rig;
    }

    inline Ref<AnimationClip> MakeSwing(f32 duration = 0.5f, f32 reach = 0.8f)
    {
        auto clip = Ref<AnimationClip>::Create();
        clip->Name = "Swing";
        clip->Duration = duration;
        for (u32 bone = 0; bone < 5u; ++bone)
        {
            BoneAnimation track;
            track.BoneName = "bone" + std::to_string(bone);
            const glm::vec3 axis = glm::normalize(glm::vec3(1.0f, static_cast<f32>(bone), 0.5f));
            track.PositionKeys = { { 0.0, { 0.0f, 0.4f, 0.0f } }, { duration, { 0.1f * static_cast<f32>(bone), 0.45f, 0.0f } } };
            track.RotationKeys = { { 0.0, glm::angleAxis(-reach, axis) }, { duration, glm::angleAxis(reach, axis) } };
            track.ScaleKeys = { { 0.0, glm::vec3(1.0f) }, { duration, glm::vec3(1.1f, 0.9f, 1.0f) } };
            clip->BoneAnimations.push_back(std::move(track));
        }
        clip->InitializeBoneCache();
        return clip;
    }

    // Two submeshes over disjoint vertex ranges, the second with vertices no
    // triangle names. Every vertex is weighted to one or two bones.
    inline Ref<MeshSource> MakeTwoPartBody()
    {
        TArray<Vertex> vertices;
        TArray<BoneInfluence> weights;
        for (u32 v = 0; v < 40u; ++v)
        {
            const f32 t = static_cast<f32>(v);
            vertices.Emplace(glm::vec3(std::sin(t), 0.05f * t, std::cos(t)), glm::normalize(glm::vec3(std::sin(t), 0.3f, std::cos(t))), glm::vec2(t / 40.0f, 0.5f));
            BoneInfluence weight;
            weight.SetBoneData(0, v % 5u, 0.75f);
            weight.SetBoneData(1, (v + 1u) % 5u, 0.25f);
            weights.Add(weight);
        }
        TArray<u32> indices;
        for (u32 v = 0; v + 2u < 18u; ++v)
            for (const u32 corner : { v, v + 1u, v + 2u })
                indices.Add(corner);
        Submesh first;
        first.m_VertexCount = 18;
        first.m_IndexCount = static_cast<u32>(indices.Num());
        Submesh second;
        second.m_BaseVertex = 18;
        second.m_VertexCount = 22;
        second.m_BaseIndex = first.m_IndexCount;
        for (u32 v = 18; v + 4u < 40u; v += 2u) // every other vertex
            for (const u32 corner : { v, v + 2u, v + 4u })
                indices.Add(corner);
        second.m_IndexCount = static_cast<u32>(indices.Num()) - second.m_BaseIndex;
        auto body = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
        body->GetBoneInfluences() = MoveTemp(weights);
        body->SetSubmeshes({ first, second });
        return body;
    }

    // Two bones, 30 and 150 degrees round Z in the second of two frames. Half a
    // vertex on each has the normal (1, 0, 0), then (0, 0.5, 0): the blend of
    // two rotations is shorter than one.
    inline CrowdClip MakeFold()
    {
        CrowdClip clip;
        clip.BoneCount = 2;
        clip.FrameCount = 2;
        clip.Duration = 1.0f;
        clip.Atlas.SetNum(2);
        const glm::vec3 axis(0.0f, 0.0f, 1.0f);
        clip.Atlas[0].Transform = glm::mat4(1.0f); // the lanes of bone 0 and bone 1
        clip.Atlas[0].Normal = glm::mat4(1.0f);
        clip.Atlas[1].Transform = glm::rotate(glm::mat4(1.0f), glm::radians(30.0f), axis);
        clip.Atlas[1].Normal = glm::rotate(glm::mat4(1.0f), glm::radians(150.0f), axis);
        return clip;
    }

    inline Ref<MeshSource> MakeFoldedBody()
    {
        TArray<Vertex> vertices;
        TArray<BoneInfluence> weights;
        for (u32 v = 0; v < 3u; ++v)
        {
            vertices.Emplace(glm::vec3(1.0f, 0.0f, static_cast<f32>(v)), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(0.0f));
            BoneInfluence weight;
            weight.SetBoneData(0, 0u, 0.5f);
            weight.SetBoneData(1, 1u, 0.5f);
            weights.Add(weight);
        }
        auto body = Ref<MeshSource>::Create(MoveTemp(vertices), TArray<u32>{ 0u, 1u, 2u });
        body->GetBoneInfluences() = MoveTemp(weights);
        return body;
    }

    // What the bones make of a vertex `t` of the way from `frame` to the next,
    // as the vertex stage does without a table: the matrices are interpolated.
    struct SkinnedVertex
    {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f };
    };
    inline SkinnedVertex SkinFromBones(const MeshSource& body, u32 vertex, const CrowdClip& clip, u32 frame, f32 t)
    {
        const auto& rest = body.GetVertices()[static_cast<i32>(vertex)];
        const auto& influence = body.GetBoneInfluences()[static_cast<i32>(vertex)];
        glm::mat4 skin(0.0f);
        for (u32 lane = 0; lane < 4u; ++lane)
        {
            if (!(influence.m_Weights[lane] > 0.0f))
                continue;
            const u32 bone = influence.m_BoneIDs[lane];
            glm::mat4 matrix = clip.Bone(frame, bone);
            if (t > 0.0f)
                matrix += (clip.Bone(frame + 1u, bone) - matrix) * t;
            skin += matrix * influence.m_Weights[lane];
        }
        return { glm::vec3(skin * glm::vec4(rest.Position, 1.0f)), glm::mat3(skin) * rest.Normal };
    }

    inline f32 DegreesBetween(const glm::vec3& a, const glm::vec3& b)
    {
        return glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b)));
    }
} // namespace OloEngine::Tests::CrowdFixtures
