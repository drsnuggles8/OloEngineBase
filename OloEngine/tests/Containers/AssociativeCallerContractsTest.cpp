#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// OLO_TEST_LAYER: unit

// =============================================================================
// AssociativeCallerContractsTest (issue #2162)
//
// What the engine's map and set users need from the container behind them,
// tested through the users' own API: Material's uniforms, MeshSource's material
// slots and Scene's entity index. No container type is named here, so the same
// file judges any container those classes are moved to. The needs are listed in
// docs/analysis/engine-capability-register.md; boat wake history has its own
// file (Functional/AnimationPhysics/BoatWakeTrailHistoryTest.cpp).
// =============================================================================

#include "TestTempDir.h"

#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/MeshBinarySerializer.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    std::string UniformName(u32 index)
    {
        // Long enough that the text cannot sit inside a small string object.
        return "u_MaterialUniforms.GeneratedParameter" + std::to_string(index);
    }

    // Slot numbers in no particular order, with gaps, and the largest one allowed.
    std::vector<std::pair<u32, AssetHandle>> ScrambledSlots()
    {
        std::vector<std::pair<u32, AssetHandle>> slots;
        for (u32 i = 0; i < 97; ++i)
        {
            const u32 slot = (i * 59u) % 97u * 7u;
            slots.emplace_back(slot, AssetHandle{ 0xA000'0000'0000'0000ull + slot });
        }
        slots.emplace_back(65535u, AssetHandle{ 42u });
        return slots;
    }

    Ref<MeshSource> MakeTriangle()
    {
        TArray<Vertex> vertices;
        vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }));
        vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }));
        vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }));
        TArray<u32> indices;
        for (u32 i = 0; i < 3; ++i)
            indices.Add(i);
        auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
        Submesh part;
        part.m_VertexCount = 3;
        part.m_IndexCount = 3;
        part.m_BoundingBox = BoundingBox({ 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f });
        mesh->GetSubmeshes().Add(part);
        return mesh;
    }

    std::vector<char> ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    }

    // IDs as the engine meets them: hand-numbered scenes, IDs that differ only in
    // their high half, and the generator's.
    std::vector<UUID> MixedIds(u32 countOfEach)
    {
        std::vector<UUID> ids;
        for (u32 i = 1; i <= countOfEach; ++i)
        {
            ids.emplace_back(static_cast<u64>(i));
            ids.emplace_back((static_cast<u64>(i) << 32u) | 0x8000'0000ull);
            ids.emplace_back();
        }
        return ids;
    }

    void ExpectResolves(const Scene& scene, UUID id, f32 expectedX)
    {
        auto found = scene.TryGetEntityWithUUID(id);
        ASSERT_TRUE(found) << "entity " << static_cast<u64>(id) << " is gone";
        EXPECT_EQ(found->GetUUID(), id);
        EXPECT_FLOAT_EQ(found->GetComponent<TransformComponent>().Translation.x, expectedX);
    }

    // N entities whose X position is their number, so a lookup that returns the
    // wrong entity cannot pass.
    Ref<Scene> MakeNumberedScene(const std::vector<UUID>& ids)
    {
        Ref<Scene> scene = Scene::Create();
        for (sizet i = 0; i < ids.size(); ++i)
        {
            Entity entity = scene->CreateEntityWithUUID(ids[i], "E" + std::to_string(i));
            entity.GetComponent<TransformComponent>().Translation.x = static_cast<f32>(i);
        }
        return scene;
    }
} // namespace

// -----------------------------------------------------------------------------
// Material uniforms: string keys, small values, set by name and read by name.
// -----------------------------------------------------------------------------

TEST(AssociativeCallerContracts, EveryUniformKeepsItsValueWhileOthersAreAdded)
{
    constexpr u32 kCount = 300;
    Ref<Material> material = Ref<Material>::Create();
    for (u32 i = 0; i < kCount; ++i)
    {
        material->Set(UniformName(i), static_cast<f32>(i));
        material->Set(UniformName(i), glm::vec3(static_cast<f32>(i), 0.0f, 1.0f));
    }

    for (u32 i = 0; i < kCount; ++i)
    {
        EXPECT_FLOAT_EQ(material->GetFloat(UniformName(i)), static_cast<f32>(i));
        EXPECT_FLOAT_EQ(material->GetVector3(UniformName(i)).x, static_cast<f32>(i))
            << "one name may hold a value of each type";
    }
    EXPECT_FLOAT_EQ(material->GetFloat("u_NeverSet"), 0.0f);
}

TEST(AssociativeCallerContracts, SettingAUniformAgainReplacesIt)
{
    Ref<Material> material = Ref<Material>::Create();
    for (u32 pass = 0; pass < 3; ++pass)
        for (u32 i = 0; i < 20; ++i)
            material->Set(UniformName(i), static_cast<f32>(pass * 100 + i));

    u32 visited = 0;
    for (const auto& [name, value] : material->GetFloatUniforms())
    {
        ++visited;
        EXPECT_GE(value, 200.0f) << name.ToStdString() << " kept an older value";
    }
    EXPECT_EQ(visited, 20u) << "the serializer walks this: a replaced uniform must be written once";
}

TEST(AssociativeCallerContracts, ACopiedMaterialDoesNotShareItsUniforms)
{
    Ref<Material> original = Ref<Material>::Create();
    for (u32 i = 0; i < 40; ++i)
        original->Set(UniformName(i), static_cast<f32>(i));

    // By value, the way StampSkinExpression and AnimatedModel hold materials.
    Material copy = *original;
    for (u32 i = 0; i < 40; ++i)
        copy.Set(UniformName(i), -1.0f);
    copy.Set("u_OnlyInTheCopy", 5.0f);

    for (u32 i = 0; i < 40; ++i)
        EXPECT_FLOAT_EQ(original->GetFloat(UniformName(i)), static_cast<f32>(i));
    EXPECT_FLOAT_EQ(original->GetFloat("u_OnlyInTheCopy"), 0.0f);

    original.Reset();
    EXPECT_FLOAT_EQ(copy.GetFloat(UniformName(7)), -1.0f);
    EXPECT_FLOAT_EQ(copy.GetFloat("u_OnlyInTheCopy"), 5.0f);
}

// AnimatedModel and AnimatedModelComponent keep materials in a TArray, which
// moves its elements bitwise when it grows. The uniforms must survive that.
TEST(AssociativeCallerContracts, UniformsSurviveTheMaterialArrayGrowing)
{
    TArray<Material> materials;
    for (u32 m = 0; m < 70; ++m)
    {
        Ref<Material> material = Ref<Material>::Create();
        for (u32 i = 0; i < 6; ++i)
            material->Set(UniformName(i), static_cast<f32>(m * 10 + i));
        materials.Add(*material);
    }

    for (u32 m = 0; m < 70; ++m)
        for (u32 i = 0; i < 6; ++i)
            EXPECT_FLOAT_EQ(materials[static_cast<i32>(m)].GetFloat(UniformName(i)), static_cast<f32>(m * 10 + i));
}

// -----------------------------------------------------------------------------
// MeshSource material slots: sparse u32 keys that reach .omesh files and packs.
// -----------------------------------------------------------------------------

TEST(AssociativeCallerContracts, MaterialSlotsAreSparseReplaceableAndRemovable)
{
    auto mesh = MakeTriangle();
    const auto slots = ScrambledSlots();
    for (const auto& [slot, handle] : slots)
        mesh->SetMaterial(slot, handle);

    for (const auto& [slot, handle] : slots)
        EXPECT_EQ(mesh->GetMaterial(slot), handle);
    EXPECT_FALSE(mesh->HasMaterial(3u)) << "a gap between two used slots is empty";

    mesh->SetMaterial(slots[5].first, AssetHandle{ 9u });
    mesh->RemoveMaterial(slots[6].first);
    EXPECT_EQ(mesh->GetMaterial(slots[5].first), AssetHandle{ 9u });
    EXPECT_FALSE(mesh->HasMaterial(slots[6].first));
    sizet visited = 0;
    for (const auto& [slot, handle] : mesh->GetMaterials())
    {
        EXPECT_NE(slot, slots[6].first);
        ++visited;
    }
    EXPECT_EQ(visited, slots.size() - 1);
}

TEST(AssociativeCallerContracts, ShrinkingTheSubmeshListPrunesExactlyTheSlotsPastIt)
{
    auto mesh = MakeTriangle();
    for (const auto& [slot, handle] : ScrambledSlots())
        mesh->SetMaterial(slot, handle);

    TArray<Submesh> parts;
    for (u32 i = 0; i < 100; ++i)
        parts.Add(mesh->GetSubmeshes()[0]);
    mesh->SetSubmeshes(parts);

    for (const auto& [slot, handle] : ScrambledSlots())
        EXPECT_EQ(mesh->HasMaterial(slot), slot < 100u) << "slot " << slot;
}

// The .omesh and asset-pack writers walk the slots in the container's order.
// Writing one mesh twice, and writing back what was read, must give the same
// bytes: otherwise cooking unchanged content changes the file.
TEST(AssociativeCallerContracts, AMeshFileIsStableAcrossWritesAndARoundTrip)
{
    auto mesh = MakeTriangle();
    for (const auto& [slot, handle] : ScrambledSlots())
        mesh->SetMaterial(slot, handle);

    const auto directory = OloEngine::Tests::TempDir();
    std::filesystem::create_directories(directory);
    const auto first = directory / "first.omesh";
    const auto again = directory / "again.omesh";
    const auto roundTrip = directory / "roundtrip.omesh";

    ASSERT_TRUE(MeshBinarySerializer::Write(first, *mesh, 1u));
    ASSERT_TRUE(MeshBinarySerializer::Write(again, *mesh, 1u));
    const Ref<MeshSource> loaded = MeshBinarySerializer::Read(first);
    ASSERT_TRUE(loaded);
    for (const auto& [slot, handle] : ScrambledSlots())
        EXPECT_EQ(loaded->GetMaterial(slot), handle) << "slot " << slot;
    ASSERT_TRUE(MeshBinarySerializer::Write(roundTrip, *loaded, 1u));

    const auto bytes = ReadBytes(first);
    ASSERT_FALSE(bytes.empty());
    EXPECT_TRUE(bytes == ReadBytes(again)) << "the same mesh was written twice with different bytes";
    EXPECT_TRUE(bytes == ReadBytes(roundTrip)) << "reading a mesh and writing it back changed the file";
}

// -----------------------------------------------------------------------------
// Scene's entity index: UUID to entity, looked up all over the engine.
// -----------------------------------------------------------------------------

TEST(AssociativeCallerContracts, EntitiesStayFindableThroughCreateAndDestroyChurn)
{
    const auto ids = MixedIds(500);
    Ref<Scene> scene = MakeNumberedScene(ids);
    for (sizet i = 0; i < ids.size(); ++i)
        ASSERT_NO_FATAL_FAILURE(ExpectResolves(*scene, ids[i], static_cast<f32>(i)));

    for (sizet i = 0; i < ids.size(); i += 3)
        scene->DestroyEntity(*scene->TryGetEntityWithUUID(ids[i]));
    for (sizet i = 0; i < ids.size(); ++i)
    {
        if (i % 3 == 0)
        {
            EXPECT_FALSE(scene->TryGetEntityWithUUID(ids[i])) << "a destroyed entity still resolves";
        }
        else
        {
            ASSERT_NO_FATAL_FAILURE(ExpectResolves(*scene, ids[i], static_cast<f32>(i)));
        }
    }

    // Undo and network respawn bring an entity back under its old ID.
    for (sizet i = 0; i < ids.size(); i += 3)
    {
        Entity entity = scene->CreateEntityWithUUID(ids[i], "Again");
        entity.GetComponent<TransformComponent>().Translation.x = -static_cast<f32>(i);
    }
    for (sizet i = 0; i < ids.size(); ++i)
    {
        const f32 x = i % 3 == 0 ? -static_cast<f32>(i) : static_cast<f32>(i);
        ASSERT_NO_FATAL_FAILURE(ExpectResolves(*scene, ids[i], x));
    }
}

TEST(AssociativeCallerContracts, ACopiedSceneFindsItsOwnEntities)
{
    const auto ids = MixedIds(300);
    Ref<Scene> source = MakeNumberedScene(ids);
    Ref<Scene> copy = Scene::Copy(source);

    for (sizet i = 0; i < ids.size(); ++i)
        ASSERT_NO_FATAL_FAILURE(ExpectResolves(*copy, ids[i], static_cast<f32>(i)));

    // Each world owns its index: emptying one leaves the other whole.
    for (const UUID id : ids)
        copy->DestroyEntity(*copy->TryGetEntityWithUUID(id));
    for (sizet i = 0; i < ids.size(); ++i)
        ASSERT_NO_FATAL_FAILURE(ExpectResolves(*source, ids[i], static_cast<f32>(i)));
}

// Audio, CPU particles and flocking run on workers side by side, and each world
// position they compose looks the entity's parent up. Lookups must not write.
TEST(AssociativeCallerContracts, ConcurrentLookupsAgree)
{
    const auto ids = MixedIds(200);
    const Ref<Scene> scene = MakeNumberedScene(ids);
    const Scene& reader = *scene;

    std::atomic<u32> wrong = 0;
    std::vector<std::thread> threads;
    for (u32 t = 0; t < 4; ++t)
    {
        threads.emplace_back(
            [&]
            {
                for (u32 pass = 0; pass < 20; ++pass)
                    for (const UUID id : ids)
                        if (const auto found = reader.TryGetEntityWithUUID(id); !found || found->GetUUID() != id)
                            ++wrong;
            });
    }
    for (auto& thread : threads)
        thread.join();
    EXPECT_EQ(wrong.load(), 0u);
}
