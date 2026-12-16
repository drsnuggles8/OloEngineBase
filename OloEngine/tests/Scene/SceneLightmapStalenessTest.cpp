// OLO_TEST_LAYER: unit
// =============================================================================
// SceneLightmapStalenessTest.cpp
//
// The bake key IS the staleness gate (issue #439): a lightmap whose stored key
// no longer matches the live scene is never sampled. These tests pin the key's
// semantics — what MUST change it (anything the bake captured) and what must
// NOT (things the bake never saw) — because both failure directions are silent:
// a key that misses an input renders confidently from stale data (the feature's
// signature failure), and a key that includes a volatile input reads as
// permanently stale.
//
// Headless, no GL: ComputeBakeKey walks the ECS and mesh CPU data only.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Asset/InstancePlacementAsset.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/LightmapAsset.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneLightmap.h"
#include "OloEngine/Scene/SceneLightmapGather.h"
#include "ProjectIsolation.h"
#include "TestTempDir.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <filesystem>
#include <fstream>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        struct StalenessFixture
        {
            Ref<Scene> World;
            Entity StaticWall;
            Entity DynamicSphere;
            Entity Light;
        };

        StalenessFixture MakeFixture()
        {
            StalenessFixture f;
            f.World = Ref<Scene>::Create();

            f.StaticWall = f.World->CreateEntity("Static Wall");
            f.StaticWall.GetComponent<TransformComponent>().Translation = { -3.0f, 2.0f, 0.0f };
            auto& wallMesh = f.StaticWall.AddComponent<MeshComponent>();
            wallMesh.m_Primitive = MeshPrimitive::Cube;
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                wallMesh.m_MeshSource = cube->GetMeshSource();
            wallMesh.m_LightmapStatic = true;
            auto& wallMaterial = f.StaticWall.AddComponent<MaterialComponent>();
            wallMaterial.m_Material.SetBaseColorFactor(glm::vec4(0.7f, 0.1f, 0.1f, 1.0f));

            f.DynamicSphere = f.World->CreateEntity("Dynamic Sphere");
            f.DynamicSphere.GetComponent<TransformComponent>().Translation = { 1.0f, 1.0f, 0.0f };
            auto& sphereMesh = f.DynamicSphere.AddComponent<MeshComponent>();
            sphereMesh.m_Primitive = MeshPrimitive::Cube;
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                sphereMesh.m_MeshSource = cube->GetMeshSource();
            // deliberately NOT lightmap-static

            f.Light = f.World->CreateEntity("Key Light");
            f.Light.GetComponent<TransformComponent>().Translation = { 0.0f, 3.0f, 0.0f };
            auto& point = f.Light.AddComponent<PointLightComponent>();
            point.m_Intensity = 8.0f;
            point.m_Range = 20.0f;

            return f;
        }
    } // namespace

    TEST(SceneLightmapStaleness, KeyIsDeterministicAcrossRecomputation)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 a = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        const u64 b = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_EQ(a, b) << "the same scene must hash to the same key — a volatile input leaked in";
        EXPECT_NE(a, 0u);
    }

    TEST(SceneLightmapStaleness, MovingAStaticEntityChangesTheKeyAndMovingItBackRestoresIt)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const LightmapBakeSignature original = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);

        auto& transform = f.StaticWall.GetComponent<TransformComponent>();
        const glm::vec3 originalPos = transform.Translation;
        transform.Translation = originalPos + glm::vec3(0.5f, 0.0f, 0.0f);
        const LightmapBakeSignature moved = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(original, moved))
            << "moving baked geometry MUST stale the bake";

        transform.Translation = originalPos;
        const LightmapBakeSignature restored = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(original, restored));
    }

    TEST(SceneLightmapStaleness, MovingADynamicEntityDoesNotChangeTheKey)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        f.DynamicSphere.GetComponent<TransformComponent>().Translation += glm::vec3(2.0f, 0.0f, 1.0f);
        const u64 afterMove = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_EQ(afterMove, original)
            << "a non-lightmap-static entity is not in the bake; moving it must not stale the lightmap";
    }

    TEST(SceneLightmapStaleness, MovingALightChangesTheKeyAndMovingItBackRestoresIt)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const LightmapBakeSignature original = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);

        // The bake consumes the light's world position (ReferenceSceneBuilder
        // parity, Scene::GetLocalLightWorldPose); for this root light that is
        // its Translation.
        auto& transform = f.Light.GetComponent<TransformComponent>();
        const glm::vec3 originalPos = transform.Translation;
        transform.Translation = originalPos + glm::vec3(0.0f, 1.0f, 0.0f);
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            original, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "the bake integrated this light from its position; moving it must stale the bake";

        transform.Translation = originalPos;
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            original, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)));
    }

    TEST(SceneLightmapStaleness, NonContributingLightIsInvisibleToTheKey)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        // Zeroing the intensity removes the light from the bake (the builder
        // rejects !(intensity > 0)), so it must leave the key too.
        auto& point = f.Light.GetComponent<PointLightComponent>();
        point.m_Intensity = 0.0f;
        const u64 withoutLight = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_NE(withoutLight, original) << "a light leaving the bake is a key change";

        // While non-contributing, its other fields are invisible: the bake
        // cannot see them, so neither may the key (else editing a disabled
        // light's colour would false-stale a bake it never touched).
        point.m_Color = glm::vec3(0.2f, 0.9f, 0.4f);
        point.m_Range = 55.0f;
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), withoutLight);
    }

    // ReferenceSceneBuilder bakes sphere area lights, and the key used to
    // skip them: adding, moving or resizing one left a stale bake reading as
    // fresh.
    TEST(SceneLightmapStaleness, ASphereAreaLightIsAKeyInput)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const LightmapBakeSignature original = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);

        Entity sphere = f.World->CreateEntity("Sphere Light");
        sphere.GetComponent<TransformComponent>().Translation = { 2.0f, 3.0f, 1.0f };
        auto& area = sphere.AddComponent<SphereAreaLightComponent>();
        area.m_Intensity = 5.0f;
        area.m_Range = 12.0f;
        area.m_Radius = 0.5f;
        const LightmapBakeSignature added = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(original, added))
            << "the bake integrates sphere area lights; adding one must stale it";

        sphere.GetComponent<TransformComponent>().Translation.x += 1.0f;
        const LightmapBakeSignature moved = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(added, moved))
            << "moving a baked sphere area light must stale the bake";

        area.m_Radius = 1.0f;
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            moved, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "the emitter radius shapes the baked light; it is a key input";

        area.m_Intensity = 0.0f;
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            original, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "a sphere area light the bake rejects must be invisible to the signature";
    }

    TEST(SceneLightmapStaleness, LightAndMaterialChangesChangeTheKey)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        f.Light.GetComponent<PointLightComponent>().m_Intensity = 9.0f;
        const u64 afterLight = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_NE(afterLight, original) << "the bake integrated this light; its intensity is a key input";

        f.Light.GetComponent<PointLightComponent>().m_Intensity = 8.0f;
        f.StaticWall.GetComponent<MaterialComponent>().m_Material.SetBaseColorFactor(glm::vec4(0.1f, 0.7f, 0.1f, 1.0f));
        const u64 afterMaterial = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_NE(afterMaterial, original) << "bounce colour comes from material factors; they are key inputs";
    }

    TEST(SceneLightmapStaleness, BakeSettingsAreKeyInputs)
    {
        StalenessFixture f = MakeFixture();
        SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        settings.SamplesPerTexel *= 2;
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);

        settings = f.World->GetLightmapSettings();
        settings.TexelsPerMeter += 1.0f;
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);

        // Enabled and Intensity are RUNTIME knobs, not bake inputs — toggling
        // them must not stale a bake (the GPU visual test relies on this to
        // A/B the same bake ON and OFF).
        settings = f.World->GetLightmapSettings();
        settings.Enabled = false;
        settings.Intensity = 0.5f;
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);
    }

    TEST(SceneLightmapStaleness, TogglingTheStaticFlagChangesTheKey)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        // Marking ANOTHER entity static changes the baked set — new key.
        f.DynamicSphere.GetComponent<MeshComponent>().m_LightmapStatic = true;
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);

        // And un-marking the wall empties/changes the set again.
        f.DynamicSphere.GetComponent<MeshComponent>().m_LightmapStatic = false;
        f.StaticWall.GetComponent<MeshComponent>().m_LightmapStatic = false;
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);
    }

    // ── Instanced receivers (issue #867) ─────────────────────────────────────
    //
    // The bake now owes one atlas region PER INSTANCE, so the key has to see
    // per-instance state. Both directions are silent if it does not: a key that
    // misses an instance move renders that instance from a region baked for
    // where it USED to be — plausible light in the wrong place — and a key that
    // misses an added instance leaves the new one with no region at all, which
    // looks exactly like an unbaked scene.

    namespace
    {
        [[nodiscard]] Entity MakeInstancedBatch(Scene& scene, u32 count)
        {
            Entity rocks = scene.CreateEntity("Rocks");
            auto& imc = rocks.AddComponent<InstancedMeshComponent>();
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                imc.MeshSource = cube->GetMeshSource();
            imc.LightmapStatic = true;
            for (u32 i = 0; i < count; ++i)
            {
                InstanceData instance;
                instance.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(i) * 3.0f, 0.0f, 0.0f));
                instance.StableID = static_cast<u64>(i) + 1u;
                imc.Instances.Add(instance);
            }
            return rocks;
        }
    } // namespace

    TEST(SceneLightmapStaleness, MovingOneInstanceChangesTheKeyAndMovingItBackRestoresIt)
    {
        StalenessFixture f = MakeFixture();
        Entity rocks = MakeInstancedBatch(*f.World, 4);
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const LightmapBakeSignature original = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);

        auto& instances = rocks.GetComponent<InstancedMeshComponent>().Instances;
        const glm::mat4 saved = instances[2].Transform;
        instances[2].Transform = glm::translate(saved, glm::vec3(0.0f, 4.0f, 0.0f));
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            original, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "an instance moved out of the region baked for it and the signature did not notice";

        instances[2].Transform = saved;
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            original, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "restoring an instance to its baked pose must restore signature match";
    }

    // An instance's colour multiplies what the bake bounces off it (issue
    // #1691), so tinting one instance stales the bake. Its alpha is applied
    // nowhere and does not. A white tint contributes nothing to the key, so a
    // bake made before the tint existed stays valid for a scene without one.
    TEST(SceneLightmapStaleness, TintingOneInstanceChangesTheKeyAndItsAlphaDoesNot)
    {
        StalenessFixture f = MakeFixture();
        Entity rocks = MakeInstancedBatch(*f.World, 4);
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        auto& instances = rocks.GetComponent<InstancedMeshComponent>().Instances;
        instances[1].Color.a = 0.25f;
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original)
            << "an instance alpha is not applied by any path, so it must not stale a bake";

        instances[1].Color = glm::vec4(1.0f, 0.2f, 0.2f, 1.0f);
        const u64 red = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);
        EXPECT_NE(red, original) << "an instance turned red and the bake that bounced it white still reads as current";

        instances[1].Color = glm::vec4(0.2f, 1.0f, 0.2f, 1.0f);
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), red);

        instances[1].Color = glm::vec4(1.0f);
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);
    }

    TEST(SceneLightmapStaleness, AddingOrRemovingAnInstanceChangesTheKey)
    {
        StalenessFixture f = MakeFixture();
        Entity rocks = MakeInstancedBatch(*f.World, 4);
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 original = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        auto& instances = rocks.GetComponent<InstancedMeshComponent>().Instances;
        InstanceData extra;
        extra.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(-9.0f, 0.0f, 0.0f));
        extra.StableID = 99;
        instances.Add(extra);
        // The new instance has NO region until a re-bake. Without the sub-key in
        // the key this would read as "still valid" and the new rock would be the
        // only unlit thing in the scene.
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);

        instances.Pop();
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), original);
    }

    TEST(SceneLightmapStaleness, InstancedBatchIsInvisibleToTheKeyUntilItIsMarkedStatic)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        const u64 before = SceneLightmapRuntime::ComputeBakeKey(*f.World, settings);

        Entity rocks = MakeInstancedBatch(*f.World, 3);
        EXPECT_NE(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), before);

        // A batch the bake never sees contributes nothing to the key either —
        // the same rule MeshComponent has followed since #439.
        rocks.GetComponent<InstancedMeshComponent>().LightmapStatic = false;
        EXPECT_EQ(SceneLightmapRuntime::ComputeBakeKey(*f.World, settings), before);
    }

    // ── Floating-origin rebase invariance (issue #2039) ──────────────────────
    //
    // Scene::RebaseOrigin translates the entire scene by one uniform offset, so
    // every receiver (MeshComponent, child MeshComponent, inline and
    // asset-backed InstancedMeshComponent) and every positional light must keep
    // the same bake key across rebases, while genuine edits after a rebase
    // still invalidate the key.
    TEST(SceneLightmapStaleness, RebaseOriginPreservesBakeKeyAcrossAllReceiversAndLights)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-rebase"), "LightmapRebase"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        constexpr glm::vec3 kFarCenter{ 50000.0f, 0.0f, -40000.0f };
        Ref<Scene> scene = Ref<Scene>::Create();

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        // 1. Root static MeshComponent.
        Entity wall = scene->CreateEntity("StaticWall");
        wall.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(-4.0f, 2.0f, 1.0f);
        auto& wallMesh = wall.AddComponent<MeshComponent>();
        wallMesh.m_MeshSource = cubeSource;
        wallMesh.m_LightmapStatic = true;

        // 2. Child static MeshComponent under a translated parent.
        Entity parent = scene->CreateEntity("Parent");
        parent.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(8.0f, 0.0f, -3.0f);
        Entity child = scene->CreateEntity("ChildWall");
        child.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.5f, 0.0f);
        auto& childMesh = child.AddComponent<MeshComponent>();
        childMesh.m_MeshSource = cubeSource;
        childMesh.m_LightmapStatic = true;
        child.SetParent(parent);

        // 3. Inline InstancedMeshComponent.
        Entity inlineRocks = scene->CreateEntity("InlineRocks");
        auto& inlineImc = inlineRocks.AddComponent<InstancedMeshComponent>();
        inlineImc.MeshSource = cubeSource;
        inlineImc.LightmapStatic = true;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), kFarCenter + glm::vec3(3.0f, 0.5f, 4.0f));
            inst.StableID = 11;
            inlineImc.Instances.Add(inst);
        }

        // 4. Asset-backed InstancedMeshComponent.
        std::vector<InstanceData> assetPlacements;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), kFarCenter + glm::vec3(6.0f, 1.0f, -2.0f));
            inst.StableID = 21;
            assetPlacements.push_back(inst);
        }
        Ref<InstancePlacementAsset> placementAsset = Ref<InstancePlacementAsset>::Create(std::move(assetPlacements));
        const AssetHandle placementHandle = AssetManager::AddMemoryOnlyAsset<InstancePlacementAsset>(placementAsset);
        ASSERT_NE(static_cast<u64>(placementHandle), 0u);

        Entity assetRocks = scene->CreateEntity("AssetRocks");
        auto& assetImc = assetRocks.AddComponent<InstancedMeshComponent>();
        assetImc.MeshSource = cubeSource;
        assetImc.LightmapStatic = true;
        assetImc.PlacementAssetHandle = placementHandle;

        // 5. All four light types (including a parented point light).
        Entity sun = scene->CreateEntity("Sun");
        auto& dl = sun.AddComponent<DirectionalLightComponent>();
        dl.m_Direction = glm::normalize(glm::vec3(0.2f, -1.0f, -0.3f));
        dl.m_Intensity = 2.0f;

        Entity pointLight = scene->CreateEntity("PointLight");
        pointLight.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 4.0f, 2.0f);
        auto& pl = pointLight.AddComponent<PointLightComponent>();
        pl.m_Intensity = 8.0f;
        pl.m_Range = 20.0f;
        pointLight.SetParent(parent);

        Entity spotLight = scene->CreateEntity("SpotLight");
        spotLight.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(-2.0f, 5.0f, 3.0f);
        auto& sl = spotLight.AddComponent<SpotLightComponent>();
        sl.m_Direction = glm::vec3(0.0f, -1.0f, 0.0f);
        sl.m_Intensity = 6.0f;
        sl.m_Range = 18.0f;

        Entity sphereLight = scene->CreateEntity("SphereLight");
        sphereLight.GetComponent<TransformComponent>().Translation = kFarCenter + glm::vec3(4.0f, 3.0f, 1.0f);
        auto& al = sphereLight.AddComponent<SphereAreaLightComponent>();
        al.m_Intensity = 5.0f;
        al.m_Range = 14.0f;
        al.m_Radius = 0.5f;

        scene->PropagateWorldTransforms();

        // Pre-unwrap shared cube mesh so Resolve does not change vertex counts mid-test.
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature sigBefore = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(sigBefore.Key, 0u);
        ASSERT_FALSE(sigBefore.Positions.IsEmpty());

        // Attach a minimal valid LightmapAsset stamped with sigBefore and verify
        // SceneLightmapRuntime::Resolve stays fresh across rebases.
        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(assetRocks.GetUUID());
        entry.SubKey = 21u | InstancedMeshComponent::AssetStableIDNamespace;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> lightmapAsset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigBefore.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigBefore.Positions));
        const AssetHandle lightmapHandle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(lightmapAsset);
        ASSERT_NE(static_cast<u64>(lightmapHandle), 0u);
        settings.LightmapAsset = lightmapHandle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        ASSERT_FALSE(runtime->IsStale());
        ASSERT_EQ(runtime->GetAtlasSize(), 4u);

        // Rebase to origin, then perform a second hop. The signature must keep
        // matching and Resolve must never treat the bake as stale.
        scene->RebaseOrigin(-kFarCenter);
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "rebasing the scene invalidated the lightmap bake signature";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale()) << "SceneLightmapRuntime marked a valid bake stale after RebaseOrigin";
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        scene->RebaseOrigin(glm::vec3{ -2048.0f, 0.0f, 1024.0f });
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "a second rebase invalidated the lightmap bake signature";

        // Genuine edits AFTER rebase must still invalidate the signature, and
        // undoing them must restore validity.
        {
            auto& wallTx = wall.GetComponent<TransformComponent>();
            wallTx.Translation.x += 0.5f;
            scene->PropagateWorldTransforms();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            wallTx.Translation.x -= 0.5f;
            scene->PropagateWorldTransforms();
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            inlineImc.Instances[0].Transform[3].x += 0.5f;
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            inlineImc.Instances[0].Transform[3].x -= 0.5f;
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            placementAsset->GetInstances()[0].Transform[3].x += 0.5f;
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            placementAsset->GetInstances()[0].Transform[3].x -= 0.5f;
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            inlineImc.Instances[0].Color = glm::vec4(0.9f, 0.2f, 0.2f, 1.0f);
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            inlineImc.Instances[0].Color = glm::vec4(1.0f);
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            auto& spotTx = spotLight.GetComponent<TransformComponent>();
            spotTx.Translation.y += 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            spotTx.Translation.y -= 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            auto& sphereTx = sphereLight.GetComponent<TransformComponent>();
            sphereTx.Translation.z += 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            sphereTx.Translation.z -= 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
        {
            auto& ptTx = pointLight.GetComponent<TransformComponent>();
            ptTx.Translation.x += 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
            ptTx.Translation.x -= 1.0f;
            scene->PropagateWorldTransforms();
            EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
                sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)));
        }
    }

    TEST(SceneLightmapStaleness, ComputeBakeKeyTreatsSignedZeroCoordinatesEquallyAcrossRebase)
    {
        StalenessFixture f = MakeFixture();
        const SceneLightmapSettings settings = f.World->GetLightmapSettings();
        auto& wallTx = f.StaticWall.GetComponent<TransformComponent>();
        wallTx.Translation = glm::vec3(-0.0f, 2.0f, 0.0f);
        f.World->PropagateWorldTransforms();
        const LightmapBakeSignature withNegZero = SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings);

        f.World->RebaseOrigin(glm::vec3{ -1024.0f, 0.0f, 0.0f });
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            withNegZero, SceneLightmapRuntime::ComputeBakeSignature(*f.World, settings)))
            << "signed zero (-0.0f vs +0.0f) must not cause a spurious bake signature mismatch across rebase";
    }

    TEST(SceneLightmapStaleness, RebaseOriginPreservesBakeKeyForNonDyadicCoordinatesAndRotatedParents)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-rebase-fractional"), "LightmapFractional"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<Scene> scene = Ref<Scene>::Create();
        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        // Non-dyadic coordinates that do not round-trip bit-identically in binary32
        // across a 1024 m rebase (0.1f and 0.3f).
        Entity wall = scene->CreateEntity("FractionalWall");
        wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.3f, 1.7f, -0.1f);
        auto& wallMesh = wall.AddComponent<MeshComponent>();
        wallMesh.m_MeshSource = cubeSource;
        wallMesh.m_LightmapStatic = true;

        // Rotated parent with a child mesh and child point light.
        Entity parent = scene->CreateEntity("RotatedParent");
        auto& parentTx = parent.GetComponent<TransformComponent>();
        parentTx.Translation = glm::vec3(1.2f, 0.3f, -0.7f);
        parentTx.SetRotationEuler(glm::vec3(0.0f, glm::radians(37.0f), 0.0f));

        Entity child = scene->CreateEntity("RotatedChildWall");
        child.GetComponent<TransformComponent>().Translation = glm::vec3(2.3f, 0.7f, -1.1f);
        auto& childMesh = child.AddComponent<MeshComponent>();
        childMesh.m_MeshSource = cubeSource;
        childMesh.m_LightmapStatic = true;
        child.SetParent(parent);

        Entity childPoint = scene->CreateEntity("RotatedChildPointLight");
        childPoint.GetComponent<TransformComponent>().Translation = glm::vec3(-1.3f, 2.1f, 0.9f);
        auto& pl = childPoint.AddComponent<PointLightComponent>();
        pl.m_Intensity = 6.0f;
        pl.m_Range = 15.0f;
        childPoint.SetParent(parent);

        Entity spotLight = scene->CreateEntity("FractionalSpotLight");
        spotLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.3f, 4.1f, -0.7f);
        auto& sl = spotLight.AddComponent<SpotLightComponent>();
        sl.m_Direction = glm::vec3(0.0f, -1.0f, 0.0f);
        sl.m_Intensity = 5.0f;
        sl.m_Range = 18.0f;

        Entity sphereLight = scene->CreateEntity("FractionalSphereLight");
        sphereLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.1f, 3.3f, 0.9f);
        auto& al = sphereLight.AddComponent<SphereAreaLightComponent>();
        al.m_Intensity = 4.0f;
        al.m_Range = 12.0f;
        al.m_Radius = 0.5f;

        // Inline instance at x = 0.1f (CodeRabbit follow-up example).
        Entity inlineRocks = scene->CreateEntity("FractionalInlineRocks");
        auto& inlineImc = inlineRocks.AddComponent<InstancedMeshComponent>();
        inlineImc.MeshSource = cubeSource;
        inlineImc.LightmapStatic = true;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f, 0.3f, -0.7f));
            inst.StableID = 101;
            inlineImc.Instances.Add(inst);
        }

        // Asset-backed instance at x = 0.3f.
        std::vector<InstanceData> assetPlacements;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.3f, 0.7f, 0.1f));
            inst.StableID = 201;
            assetPlacements.push_back(inst);
        }
        Ref<InstancePlacementAsset> placementAsset = Ref<InstancePlacementAsset>::Create(std::move(assetPlacements));
        const AssetHandle placementHandle = AssetManager::AddMemoryOnlyAsset<InstancePlacementAsset>(placementAsset);
        ASSERT_NE(static_cast<u64>(placementHandle), 0u);

        Entity assetRocks = scene->CreateEntity("FractionalAssetRocks");
        auto& assetImc = assetRocks.AddComponent<InstancedMeshComponent>();
        assetImc.MeshSource = cubeSource;
        assetImc.LightmapStatic = true;
        assetImc.PlacementAssetHandle = placementHandle;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature sigBefore = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(sigBefore.Key, 0u);
        ASSERT_FALSE(sigBefore.Positions.IsEmpty());

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(wall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> lightmapAsset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigBefore.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigBefore.Positions));
        const AssetHandle lightmapHandle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(lightmapAsset);
        ASSERT_NE(static_cast<u64>(lightmapHandle), 0u);
        settings.LightmapAsset = lightmapHandle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        ASSERT_FALSE(runtime->IsStale());
        ASSERT_EQ(runtime->GetAtlasSize(), 4u);

        // Plain 1 km rebase: non-dyadic coordinates must keep the signature
        // valid and Resolve must not falsely mark the bake stale.
        scene->RebaseOrigin(glm::vec3{ -1024.0f, 0.0f, 0.0f });
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1024 m rebase invalidated the lightmap signature for non-dyadic coordinates";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale()) << "Resolve falsely marked a valid bake stale after 1024 m rebase";
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // Second hop along Z (default 2048 m rebase threshold).
        scene->RebaseOrigin(glm::vec3{ 0.0f, 0.0f, -2048.0f });
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "2048 m rebase invalidated the lightmap signature for non-dyadic coordinates";

        // A real 1 cm edit after the rebase still invalidates the signature.
        inlineImc.Instances[0].Transform[3].x += 0.01f;
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1 cm edit after rebase failed to invalidate the bake signature";
    }

    TEST(SceneLightmapStaleness, ComputeBakeKeyDetectsOneMeterEditAtLargeWorldOrigin)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-rebase-large-origin"), "LightmapLargeOrigin"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<Scene> scene = Ref<Scene>::Create();
        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        // Push m_WorldOrigin to 2^24 (16777216.0f), where f32 ULP is 2.0f:
        //  - `+1.0f + 16777216.0f == 16777216.0f` in single precision;
        //  - `-1.0f - 16777216.0f == -16777216.0f` in single precision (which
        //    pins the asset-backed HasCanonicalWorldPosition path on subtraction).
        constexpr f32 kLargeOriginX = 16777216.0f;
        scene->RebaseOrigin(glm::vec3{ -kLargeOriginX, 0.0f, 0.0f });
        ASSERT_NEAR(scene->GetWorldOrigin().x, kLargeOriginX, 1e-3f);

        Entity wall = scene->CreateEntity("LargeOriginWall");
        wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
        auto& wallMesh = wall.AddComponent<MeshComponent>();
        wallMesh.m_MeshSource = cubeSource;
        wallMesh.m_LightmapStatic = true;

        Entity inlineRocks = scene->CreateEntity("LargeOriginInline");
        auto& inlineImc = inlineRocks.AddComponent<InstancedMeshComponent>();
        inlineImc.MeshSource = cubeSource;
        inlineImc.LightmapStatic = true;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            inst.StableID = 301;
            inlineImc.Instances.Add(inst);
        }

        std::vector<InstanceData> assetPlacements;
        {
            InstanceData inst;
            inst.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            inst.StableID = 302;
            assetPlacements.push_back(inst);
        }
        Ref<InstancePlacementAsset> placementAsset = Ref<InstancePlacementAsset>::Create(std::move(assetPlacements));
        const AssetHandle placementHandle = AssetManager::AddMemoryOnlyAsset<InstancePlacementAsset>(placementAsset);
        ASSERT_NE(static_cast<u64>(placementHandle), 0u);

        Entity assetRocks = scene->CreateEntity("LargeOriginAsset");
        auto& assetImc = assetRocks.AddComponent<InstancedMeshComponent>();
        assetImc.MeshSource = cubeSource;
        assetImc.LightmapStatic = true;
        assetImc.PlacementAssetHandle = placementHandle;

        Entity light = scene->CreateEntity("LargeOriginPointLight");
        light.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.0f);
        auto& pl = light.AddComponent<PointLightComponent>();
        pl.m_Intensity = 8.0f;
        pl.m_Range = 20.0f;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature sigBefore = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(sigBefore.Key, 0u);

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(wall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> lightmapAsset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigBefore.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigBefore.Positions));
        const AssetHandle lightmapHandle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(lightmapAsset);
        ASSERT_NE(static_cast<u64>(lightmapHandle), 0u);
        settings.LightmapAsset = lightmapHandle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        ASSERT_FALSE(runtime->IsStale());
        ASSERT_EQ(runtime->GetAtlasSize(), 4u);

        // 1 m edit on static mesh near rebased origin must stale the bake.
        wall.GetComponent<TransformComponent>().Translation.x = 1.0f;
        scene->PropagateWorldTransforms();
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1 m static mesh edit at worldOrigin = 2^24 did not stale the bake signature";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale()) << "Resolve did not stale on 1 m static mesh edit at worldOrigin = 2^24";
        wall.GetComponent<TransformComponent>().Translation.x = 0.0f;
        scene->PropagateWorldTransforms();
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // 1 m edit on inline instance near rebased origin must stale the bake.
        inlineImc.Instances[0].Transform[3].x = 1.0f;
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1 m inline instance edit at worldOrigin = 2^24 did not stale the bake signature";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale()) << "Resolve did not stale on 1 m inline instance edit at worldOrigin = 2^24";
        inlineImc.Instances[0].Transform[3].x = 0.0f;
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // 1 m edit on asset-backed instance at worldOrigin = 2^24 in the -X
        // direction (`-1.0f - 2^24 == -2^24` in f32) pins HasCanonicalWorldPosition:
        // removing that path makes subtraction collapse both 0.0f and -1.0f to -2^24.
        placementAsset->GetInstances()[0].Transform[3].x = -1.0f;
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1 m asset-backed instance edit (-1 m) at worldOrigin = 2^24 did not stale the bake signature";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale()) << "Resolve did not stale on -1 m asset-backed edit at worldOrigin = 2^24";
        placementAsset->GetInstances()[0].Transform[3].x = 0.0f;
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // 1 m edit on point light near rebased origin must stale the bake.
        light.GetComponent<TransformComponent>().Translation.x = 1.0f;
        scene->PropagateWorldTransforms();
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "1 m point light edit at worldOrigin = 2^24 did not stale the bake signature";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale()) << "Resolve did not stale on 1 m point light edit at worldOrigin = 2^24";
        light.GetComponent<TransformComponent>().Translation.x = 0.0f;
        scene->PropagateWorldTransforms();
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);
    }

    // Regression for PR #2053 review defect #1: any fixed-grid position hash
    // breaks rebase invariance at grid half-boundaries and on large rebase hops.
    // All four concrete review scenarios must keep Resolve() valid, while a 5 cm
    // edit at origin must stale it (including on steady-state throttled Resolve
    // without calling Invalidate()).
    TEST(SceneLightmapStaleness, RebaseOriginPreservesValidityAcrossHalfMillimeterBoundariesAndLargeHops)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-rebase-boundaries"), "LightmapBoundaries"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        auto attachBakedAsset = [&](Scene& scene, Entity receiverEntity) -> Ref<SceneLightmapRuntime>
        {
            scene.PropagateWorldTransforms();
            for (const LightmapReceiver& r : GatherLightmapReceivers(scene))
                EXPECT_TRUE(PrepareReceiverForBake(r));

            SceneLightmapSettings settings = scene.GetLightmapSettings();
            const LightmapBakeSignature sig = SceneLightmapRuntime::ComputeBakeSignature(scene, settings);
            EXPECT_NE(sig.Key, 0u);

            TArray<f32> texels;
            texels.SetNumZeroed(4 * 4 * 4);
            TArray<LightmapEntityEntry> entries;
            LightmapEntityEntry entry;
            entry.EntityUUID = static_cast<u64>(receiverEntity.GetUUID());
            entry.SubKey = 0;
            entry.Page = 0;
            entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
            entries.Add(entry);
            Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
                4u, 4u, 1u, sig.Key, std::move(texels), std::move(entries),
                TArray<LightmapBakePosition>(sig.Positions));
            const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
            EXPECT_NE(static_cast<u64>(handle), 0u);
            settings.LightmapAsset = handle;
            scene.SetLightmapSettings(settings);

            auto runtime = Ref<SceneLightmapRuntime>::Create();
            runtime->Resolve(scene);
            EXPECT_FALSE(runtime->IsStale());
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
            return runtime;
        };

        auto resolveAfterThrottle = [](SceneLightmapRuntime& runtime, Scene& scene)
        {
            // Advance past kResolveRecheckIntervalFrames (15) without calling
            // Invalidate(), exercising the steady-state Resolve fast path.
            for (u32 i = 0; i < 20; ++i)
                runtime.Resolve(scene);
        };

        // Scenario 1: Positive half-mm coordinate (x = 0.0005f) + 1024 m rebase.
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity wall = scene->CreateEntity("HalfMmPos");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.0005f, 1.0f, 0.0f);
            auto& mesh = wall.AddComponent<MeshComponent>();
            mesh.m_MeshSource = cubeSource;
            mesh.m_LightmapStatic = true;

            auto runtime = attachBakedAsset(*scene, wall);
            const u64 genBefore = runtime->GetResolveGeneration();
            scene->RebaseOrigin(glm::vec3{ -1024.0f, 0.0f, 0.0f });
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 1: steady-state Resolve staled on x = 0.0005f + (-1024 m)";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
            EXPECT_EQ(runtime->GetResolveGeneration(), genBefore)
                << "pure rebase should stay on the steady-state Resolve fast path";
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 1: x = 0.0005f + (-1024 m) rebase falsely staled bake";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);

            // 5 cm edit at origin must stale the bake even without Invalidate(),
            // and moving the wall back must un-stale it on the next recheck.
            scene->RebaseOrigin(glm::vec3{ 1024.0f, 0.0f, 0.0f });
            wall.GetComponent<TransformComponent>().Translation.x += 0.05f;
            scene->PropagateWorldTransforms();
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_TRUE(runtime->IsStale()) << "5 cm edit at origin failed to stale steady-state Resolve";
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_TRUE(runtime->IsStale()) << "5 cm edit at origin failed to stale after Invalidate";

            wall.GetComponent<TransformComponent>().Translation.x = 0.0005f;
            scene->PropagateWorldTransforms();
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_FALSE(runtime->IsStale()) << "restoring wall to baked position failed to un-stale Resolve";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
        }

        // Scenario 2: Negative half-mm coordinate (x = -0.0005f) + 2048 m rebase.
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity wall = scene->CreateEntity("HalfMmNeg");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(-0.0005f, 1.0f, 0.0f);
            auto& mesh = wall.AddComponent<MeshComponent>();
            mesh.m_MeshSource = cubeSource;
            mesh.m_LightmapStatic = true;

            auto runtime = attachBakedAsset(*scene, wall);
            scene->RebaseOrigin(glm::vec3{ -2048.0f, 0.0f, 0.0f });
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 2: steady-state Resolve staled on x = -0.0005f + (-2048 m)";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 2: x = -0.0005f + (-2048 m) rebase falsely staled bake";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
        }

        // Scenario 3: RotatedChildPointLight + (+4096 m) rebase.
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity wall = scene->CreateEntity("Wall");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.3f, 1.7f, -0.1f);
            auto& mesh = wall.AddComponent<MeshComponent>();
            mesh.m_MeshSource = cubeSource;
            mesh.m_LightmapStatic = true;

            Entity parent = scene->CreateEntity("RotatedParent");
            auto& parentTx = parent.GetComponent<TransformComponent>();
            parentTx.Translation = glm::vec3(1.2f, 0.3f, -0.7f);
            parentTx.SetRotationEuler(glm::vec3(0.0f, glm::radians(37.0f), 0.0f));

            Entity childPoint = scene->CreateEntity("RotatedChildPointLight");
            childPoint.GetComponent<TransformComponent>().Translation = glm::vec3(-1.3f, 2.1f, 0.9f);
            auto& pl = childPoint.AddComponent<PointLightComponent>();
            pl.m_Intensity = 6.0f;
            pl.m_Range = 15.0f;
            childPoint.SetParent(parent);

            auto runtime = attachBakedAsset(*scene, wall);
            scene->RebaseOrigin(glm::vec3{ 4096.0f, 0.0f, 0.0f });
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_FALSE(runtime->IsStale())
                << "Scenario 3: steady-state Resolve staled on RotatedChildPointLight + (+4096 m)";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_FALSE(runtime->IsStale())
                << "Scenario 3: RotatedChildPointLight + (+4096 m) rebase falsely staled bake";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
        }

        // Scenario 4: Large 50 km rebase at x = 0.1f.
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity wall = scene->CreateEntity("FarHopWall");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.1f, 1.0f, 0.0f);
            auto& mesh = wall.AddComponent<MeshComponent>();
            mesh.m_MeshSource = cubeSource;
            mesh.m_LightmapStatic = true;

            auto runtime = attachBakedAsset(*scene, wall);
            scene->RebaseOrigin(glm::vec3{ -50000.0f, 0.0f, 0.0f });
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 4: steady-state Resolve staled on x = 0.1f + (-50000 m)";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_FALSE(runtime->IsStale()) << "Scenario 4: x = 0.1f + (-50000 m) rebase falsely staled bake";
            EXPECT_EQ(runtime->GetAtlasSize(), 4u);
        }

        // Direct 5 cm edit at origin (no prior rebase) must stale Resolve().
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity wall = scene->CreateEntity("OriginFiveCmWall");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
            auto& mesh = wall.AddComponent<MeshComponent>();
            mesh.m_MeshSource = cubeSource;
            mesh.m_LightmapStatic = true;

            auto runtime = attachBakedAsset(*scene, wall);
            wall.GetComponent<TransformComponent>().Translation.x = 0.05f;
            scene->PropagateWorldTransforms();
            resolveAfterThrottle(*runtime, *scene);
            EXPECT_TRUE(runtime->IsStale()) << "5 cm edit at origin failed to stale steady-state Resolve";
            runtime->Invalidate();
            runtime->Resolve(*scene);
            EXPECT_TRUE(runtime->IsStale()) << "5 cm edit at origin failed to stale Resolve";
        }
    }

    TEST(SceneLightmapStaleness, DistantXCoordinateDoesNotHideOneCentimeterEditOnY)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-per-axis-tolerance"), "LightmapPerAxis"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        Ref<Scene> scene = Ref<Scene>::Create();
        Entity wall = scene->CreateEntity("DistantWall");
        wall.GetComponent<TransformComponent>().Translation = glm::vec3(50000.0f, 0.0f, 0.0f);
        auto& mesh = wall.AddComponent<MeshComponent>();
        mesh.m_MeshSource = cubeSource;
        mesh.m_LightmapStatic = true;

        Entity light = scene->CreateEntity("DistantPointLight");
        light.GetComponent<TransformComponent>().Translation = glm::vec3(50000.0f, 0.0f, 0.0f);
        auto& pl = light.AddComponent<PointLightComponent>();
        pl.m_Intensity = 8.0f;
        pl.m_Range = 20.0f;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature sigBefore = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(sigBefore.Key, 0u);

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(wall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigBefore.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigBefore.Positions));
        const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
        ASSERT_NE(static_cast<u64>(handle), 0u);
        settings.LightmapAsset = handle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        ASSERT_FALSE(runtime->IsStale());
        ASSERT_EQ(runtime->GetAtlasSize(), 4u);

        // Moving the point light from (50000, 0, 0) to (50000, 0.01, 0) must
        // stale the bake: X's 50 km float spacing must not widen Y's tolerance.
        light.GetComponent<TransformComponent>().Translation.y = 0.01f;
        scene->PropagateWorldTransforms();
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "distant X coordinate hid a 1 cm point-light edit on Y";
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale()) << "Resolve did not stale on a 1 cm point-light Y edit at X = 50000";

        // Restoring the light restores the resolved atlas, and rebasing along X
        // by -50000 m keeps the bake fresh while still catching a 1 cm Y edit on
        // the static receiver.
        light.GetComponent<TransformComponent>().Translation.y = 0.0f;
        scene->PropagateWorldTransforms();
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        scene->RebaseOrigin(glm::vec3{ -50000.0f, 0.0f, 0.0f });
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale()) << "rebasing along X falsely staled a valid bake";
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        wall.GetComponent<TransformComponent>().Translation.y = 0.01f;
        scene->PropagateWorldTransforms();
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(
            sigBefore, SceneLightmapRuntime::ComputeBakeSignature(*scene, settings)))
            << "baked X = 50000 magnitude hid a 1 cm receiver edit on Y after rebase";
    }

    TEST(SceneLightmapStaleness, NonFiniteReceiverIsExcludedFromBakeSignatureAndValidAsset)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-nonfinite-receiver"), "LightmapNonFiniteReceiver"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        Ref<Scene> scene = Ref<Scene>::Create();
        Entity validWall = scene->CreateEntity("ValidWall");
        validWall.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);
        auto& validMesh = validWall.AddComponent<MeshComponent>();
        validMesh.m_MeshSource = cubeSource;
        validMesh.m_LightmapStatic = true;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature baselineSig = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(baselineSig.Key, 0u);
        ASSERT_EQ(baselineSig.Positions.Num(), 1);

        // Add a static mesh with a NaN translation and an inline instance with
        // an Inf translation; both are skipped by Prepare and ReferenceSceneBuilder.
        Entity nanWall = scene->CreateEntity("NaNWall");
        nanWall.GetComponent<TransformComponent>().Translation =
            glm::vec3(std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f);
        auto& nanMesh = nanWall.AddComponent<MeshComponent>();
        nanMesh.m_MeshSource = cubeSource;
        nanMesh.m_LightmapStatic = true;

        Entity infBatch = scene->CreateEntity("InfInstancedBatch");
        auto& infImc = infBatch.AddComponent<InstancedMeshComponent>();
        infImc.MeshSource = cubeSource;
        infImc.LightmapStatic = true;
        {
            InstanceData badInst;
            badInst.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(std::numeric_limits<f32>::infinity(), 0.0f, 0.0f));
            badInst.StableID = 42;
            infImc.Instances.Add(badInst);
        }

        scene->PropagateWorldTransforms();
        const LightmapBakeSignature sigWithBad = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        EXPECT_EQ(sigWithBad.Key, baselineSig.Key)
            << "skipped non-finite receivers must not alter the bake key";
        EXPECT_EQ(sigWithBad.Positions.Num(), baselineSig.Positions.Num())
            << "skipped non-finite receivers must not append entries to the position table";

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(validWall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigWithBad.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigWithBad.Positions));
        ASSERT_TRUE(asset->Validate()) << "persisted bake asset with skipped non-finite receiver failed Validate()";

        std::vector<u8> encoded;
        EXPECT_TRUE(LightmapSerializer::EncodeToBytes(*asset, encoded, "nonfinite-receiver-bake"))
            << "LightmapSerializer refused a bake whose only bad receiver was skipped";

        const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
        ASSERT_NE(static_cast<u64>(handle), 0u);
        settings.LightmapAsset = handle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // Repairing the previously NaN receiver brings it into the bake set and stales the bake.
        nanWall.GetComponent<TransformComponent>().Translation = glm::vec3(4.0f, 0.0f, 0.0f);
        scene->PropagateWorldTransforms();
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale());
    }

    TEST(SceneLightmapStaleness, RejectedPositionalLightsAreExcludedFromBakeSignature)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-rejected-lights"), "LightmapRejectedLights"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        Ref<Scene> scene = Ref<Scene>::Create();
        Entity wall = scene->CreateEntity("Wall");
        wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
        auto& mesh = wall.AddComponent<MeshComponent>();
        mesh.m_MeshSource = cubeSource;
        mesh.m_LightmapStatic = true;

        Entity validLight = scene->CreateEntity("ValidLight");
        validLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
        auto& validPoint = validLight.AddComponent<PointLightComponent>();
        validPoint.m_Intensity = 5.0f;
        validPoint.m_Range = 15.0f;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature baselineSig = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(baselineSig.Key, 0u);
        ASSERT_EQ(baselineSig.Positions.Num(), 2);

        // Parent + child at X = 2e38f each: local translations are finite, but
        // composed world position overflows to +inf so ReferenceSceneBuilder skips them.
        Entity farParent = scene->CreateEntity("OverflowParent");
        farParent.GetComponent<TransformComponent>().Translation = glm::vec3(2.0e38f, 0.0f, 0.0f);

        Entity overflowPoint = scene->CreateEntity("OverflowPoint");
        overflowPoint.GetComponent<TransformComponent>().Translation = glm::vec3(2.0e38f, 0.0f, 0.0f);
        auto& op = overflowPoint.AddComponent<PointLightComponent>();
        op.m_Intensity = 5.0f;
        op.m_Range = 10.0f;
        overflowPoint.SetParent(farParent);

        Entity overflowSpot = scene->CreateEntity("OverflowSpot");
        overflowSpot.GetComponent<TransformComponent>().Translation = glm::vec3(2.0e38f, 0.0f, 0.0f);
        auto& os = overflowSpot.AddComponent<SpotLightComponent>();
        os.m_Intensity = 5.0f;
        os.m_Range = 10.0f;
        overflowSpot.SetParent(farParent);

        Entity overflowSphere = scene->CreateEntity("OverflowSphere");
        overflowSphere.GetComponent<TransformComponent>().Translation = glm::vec3(2.0e38f, 0.0f, 0.0f);
        auto& oa = overflowSphere.AddComponent<SphereAreaLightComponent>();
        oa.m_Intensity = 5.0f;
        oa.m_Range = 10.0f;
        oa.m_Radius = 0.5f;
        overflowSphere.SetParent(farParent);

        // Also root lights with non-finite color or non-finite range, and a directional light with Inf intensity.
        Entity nanColorPoint = scene->CreateEntity("NaNColorPoint");
        nanColorPoint.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 0.0f);
        auto& ncp = nanColorPoint.AddComponent<PointLightComponent>();
        ncp.m_Intensity = 4.0f;
        ncp.m_Color = glm::vec3(std::numeric_limits<f32>::quiet_NaN(), 1.0f, 1.0f);

        Entity infRangePoint = scene->CreateEntity("InfRangePoint");
        infRangePoint.GetComponent<TransformComponent>().Translation = glm::vec3(2.0f, 2.0f, 0.0f);
        auto& irp = infRangePoint.AddComponent<PointLightComponent>();
        irp.m_Intensity = 4.0f;
        irp.m_Range = std::numeric_limits<f32>::infinity();

        Entity infDir = scene->CreateEntity("InfDirLight");
        auto& idl = infDir.AddComponent<DirectionalLightComponent>();
        idl.m_Intensity = std::numeric_limits<f32>::infinity();

        scene->PropagateWorldTransforms();
        const LightmapBakeSignature sigWithRejected = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        EXPECT_EQ(sigWithRejected.Key, baselineSig.Key)
            << "lights rejected by ReferenceSceneBuilder must not alter the bake key";
        EXPECT_EQ(sigWithRejected.Positions.Num(), baselineSig.Positions.Num())
            << "lights rejected by ReferenceSceneBuilder must not append entries to the position table";

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(wall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sigWithRejected.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sigWithRejected.Positions));
        ASSERT_TRUE(asset->Validate()) << "asset containing signature with skipped lights failed Validate()";

        std::vector<u8> encoded;
        EXPECT_TRUE(LightmapSerializer::EncodeToBytes(*asset, encoded, "rejected-lights-bake"));

        const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
        ASSERT_NE(static_cast<u64>(handle), 0u);
        settings.LightmapAsset = handle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // Bringing one overflowed light back into finite world space makes it
        // accepted while the remaining overflowed siblings stay excluded.
        overflowPoint.GetComponent<TransformComponent>().Translation = glm::vec3(-2.0e38f, 4.0f, 0.0f);
        scene->PropagateWorldTransforms();
        const LightmapBakeSignature sigRepaired = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        EXPECT_NE(sigRepaired.Key, baselineSig.Key);
        EXPECT_EQ(sigRepaired.Positions.Num(), baselineSig.Positions.Num() + 1);
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale());
    }

    TEST(SceneLightmapStaleness, IdenticalPositionsAtFloatMaxStayFreshAndMovedStales)
    {
        ProjectIsolation::ScopedProjectRestore projectGuard;
        ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(
            OloEngine::Tests::TempDir("lightmap-float-max-position"), "LightmapFloatMaxPosition"));
        ProjectIsolation::ScopedMemoryAssetGuard memoryAssetGuard;

        Ref<MeshSource> cubeSource;
        if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
            cubeSource = cube->GetMeshSource();
        ASSERT_TRUE(cubeSource);

        Ref<Scene> scene = Ref<Scene>::Create();
        Entity wall = scene->CreateEntity("Wall");
        wall.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
        auto& mesh = wall.AddComponent<MeshComponent>();
        mesh.m_MeshSource = cubeSource;
        mesh.m_LightmapStatic = true;

        constexpr f32 kMaxFinite = std::numeric_limits<f32>::max();
        Entity extremeLight = scene->CreateEntity("FloatMaxPointLight");
        extremeLight.GetComponent<TransformComponent>().Translation = glm::vec3(kMaxFinite, -kMaxFinite, 0.0f);
        auto& pl = extremeLight.AddComponent<PointLightComponent>();
        pl.m_Intensity = 5.0f;
        pl.m_Range = 15.0f;

        scene->PropagateWorldTransforms();
        for (const LightmapReceiver& r : GatherLightmapReceivers(*scene))
            ASSERT_TRUE(PrepareReceiverForBake(r));

        SceneLightmapSettings settings = scene->GetLightmapSettings();
        const LightmapBakeSignature sig = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        ASSERT_NE(sig.Key, 0u);
        ASSERT_EQ(sig.Positions.Num(), 2);
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(sig, sig))
            << "identical finite positions at +/-f32::max() must match";

        TArray<f32> texels;
        texels.SetNumZeroed(4 * 4 * 4);
        TArray<LightmapEntityEntry> entries;
        LightmapEntityEntry entry;
        entry.EntityUUID = static_cast<u64>(wall.GetUUID());
        entry.SubKey = 0;
        entry.Page = 0;
        entry.ScaleOffset = glm::vec4(0.5f, 0.5f, 0.0f, 0.0f);
        entries.Add(entry);
        Ref<LightmapAsset> asset = Ref<LightmapAsset>::Create(
            4u, 4u, 1u, sig.Key, std::move(texels), std::move(entries),
            TArray<LightmapBakePosition>(sig.Positions));
        ASSERT_TRUE(asset->Validate());

        const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<LightmapAsset>(asset);
        ASSERT_NE(static_cast<u64>(handle), 0u);
        settings.LightmapAsset = handle;
        scene->SetLightmapSettings(settings);

        auto runtime = Ref<SceneLightmapRuntime>::Create();
        runtime->Resolve(*scene);
        EXPECT_FALSE(runtime->IsStale());
        EXPECT_EQ(runtime->GetAtlasSize(), 4u);

        // Validation must not be weakened by the zero-difference fast path.
        {
            LightmapBakeSignature negMag = sig;
            negMag.Positions[1].RebasedMagnitude.x = -1.0f;
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(negMag, sig));
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(sig, negMag));

            LightmapBakeSignature nanMag = sig;
            nanMag.Positions[1].RebasedMagnitude.x = std::numeric_limits<f32>::quiet_NaN();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(nanMag, sig));
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(sig, nanMag));

            LightmapBakeSignature infPos = sig;
            infPos.Positions[1].CanonicalPosition.x = std::numeric_limits<f64>::infinity();
            EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(infPos, infPos));
        }

        // ULP spacing at f32::max() must stay finite (1 ULP inside tolerance, 5 ULPs outside).
        const f32 oneUlpDown = std::nextafter(kMaxFinite, 0.0f);
        extremeLight.GetComponent<TransformComponent>().Translation = glm::vec3(oneUlpDown, -kMaxFinite, 0.0f);
        scene->PropagateWorldTransforms();
        const LightmapBakeSignature oneUlpSig = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        EXPECT_TRUE(SceneLightmapRuntime::SignaturesMatch(sig, oneUlpSig))
            << "1 ULP step from f32::max() must stay within the 4-ULP tolerance";

        f32 fiveUlpsDown = kMaxFinite;
        for (int i = 0; i < 5; ++i)
            fiveUlpsDown = std::nextafter(fiveUlpsDown, 0.0f);
        extremeLight.GetComponent<TransformComponent>().Translation = glm::vec3(fiveUlpsDown, -kMaxFinite, 0.0f);
        scene->PropagateWorldTransforms();
        const LightmapBakeSignature fiveUlpSig = SceneLightmapRuntime::ComputeBakeSignature(*scene, settings);
        EXPECT_FALSE(SceneLightmapRuntime::SignaturesMatch(sig, fiveUlpSig))
            << "5 ULP step from f32::max() must exceed the 4-ULP tolerance without ULP overflow";

        // Moving the light to the origin must stale the resolved runtime.
        extremeLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
        scene->PropagateWorldTransforms();
        runtime->Invalidate();
        runtime->Resolve(*scene);
        EXPECT_TRUE(runtime->IsStale());
    }
} // namespace OloEngine::Tests
