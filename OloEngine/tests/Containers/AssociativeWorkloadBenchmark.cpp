#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// OLO_TEST_LAYER: unit

// =============================================================================
// AssociativeWorkloadBenchmark (issue #2162)
//
// The four workloads behind the engine's map users, at the sizes the tree
// really has (docs/analysis/engine-capability-register.md): material uniforms,
// the scene's entity index and Scene::Copy, snow deformer history and boat wake
// history. It measures ONE build. Candidates are compared by building this file
// against each of them and running the builds in alternation.
//
// DISABLED_ on purpose: it is an instrument, not a gate, and it asserts no time.
//
//   build-cached\OloEngine\tests\Release\OloEngine-Tests.exe
//     --gtest_also_run_disabled_tests
//     --gtest_filter=AssociativeWorkloadBenchmark.*
//
// "production" rows call the engine class that owns the map, so they follow
// whatever container that class uses. "replay" rows repeat the exact sequence of
// map operations of a private production loop, on TBenchMap below, because the
// real loop needs a GPU (snow) or drowns in physics (wakes). TBenchMap is the
// only container name in this file: a candidate build changes it, and the four
// functions under it, together with the production members.
//
// Time and memory are measured in separate passes, since counting slows the
// allocator down. Allocations through FMemory are always counted. Those through
// operator new are counted when the tree is configured with
// -DOLO_TESTS_COUNT_OPERATOR_NEW=ON; without it a standard container's nodes
// would be missing from its row, so the header line says which it was.
// =============================================================================

#include "OloEngine/Containers/Map.h"
#include "OloEngine/Memory/UnrealMemory.h"
#include "OloEngine/Physics3D/BoatWakeSystem.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Templates/UnrealTemplate.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <malloc.h> // _msize / malloc_usable_size

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    // ---- The container under test -------------------------------------------

    template<typename Key, typename Value>
    using TBenchMap = TMap<Key, Value>;

    template<typename Key, typename Value>
    Value* Lookup(TBenchMap<Key, Value>& map, const Key& key)
    {
        return map.Find(key);
    }

    template<typename Key, typename Value>
    void Insert(TBenchMap<Key, Value>& map, const Key& key, const Value& value)
    {
        map.Add(key, value);
    }

    template<typename Key, typename Value>
    Value& FindOrInsert(TBenchMap<Key, Value>& map, const Key& key, Value&& fallback)
    {
        return map.FindOrAdd(key, std::move(fallback));
    }

    template<typename Key, typename Value>
    void Erase(TBenchMap<Key, Value>& map, const Key& key)
    {
        map.Remove(key);
    }

    // ---- Counting allocations -----------------------------------------------

    struct AllocationCounters
    {
        std::atomic<bool> Active = false;
        std::atomic<i64> Calls = 0;
        std::atomic<i64> Bytes = 0;
        std::atomic<i64> Live = 0;
        std::atomic<i64> Peak = 0;

        void Reset()
        {
            Calls = 0;
            Bytes = 0;
            Live = 0;
            Peak = 0;
        }

        void Moved(i64 oldSize, i64 newSize)
        {
            if (newSize > 0)
            {
                ++Calls;
                Bytes += newSize;
            }
            const i64 live = Live.fetch_add(newSize - oldSize) + newSize - oldSize;
            i64 peak = Peak.load();
            while (live > peak && !Peak.compare_exchange_weak(peak, live))
            {
            }
        }
    };
    constinit AllocationCounters s_Counters;

    // Set while the size table below allocates for itself.
    thread_local bool t_InsideCounter = false;

    // Stands in front of the engine allocator while a pass is counted. It keeps
    // the size of each block it handed out, because the allocator underneath
    // cannot report one on every platform. A block from before the pass has no
    // recorded size and counts as zero when it is freed.
    class CountingMalloc final : public FMalloc
    {
      public:
        explicit CountingMalloc(FMalloc* inner)
            : m_Inner(inner)
        {
        }

        void* Malloc(sizet count, u32 alignment) override
        {
            void* result = m_Inner->Malloc(count, alignment);
            Record(nullptr, result, count);
            return result;
        }

        void* Realloc(void* original, sizet count, u32 alignment) override
        {
            void* result = m_Inner->Realloc(original, count, alignment);
            Record(original, result, count);
            return result;
        }

        void Free(void* original) override
        {
            // Forget the block first: once freed, another thread may be given
            // the same address.
            Record(original, nullptr, 0);
            m_Inner->Free(original);
        }

        sizet QuantizeSize(sizet count, u32 alignment) override
        {
            return m_Inner->QuantizeSize(count, alignment);
        }

        bool GetAllocationSize(void* original, sizet& sizeOut) override
        {
            return m_Inner->GetAllocationSize(original, sizeOut);
        }

        bool IsInternallyThreadSafe() const override
        {
            return m_Inner->IsInternallyThreadSafe();
        }

        // Drop the blocks of the previous pass. Those that outlived it were freed
        // past this proxy, so their addresses may belong to other blocks by now.
        void ForgetBlocks()
        {
            const std::scoped_lock lock(m_Mutex);
            const TGuardValue<bool> inside(t_InsideCounter, true);
            m_Sizes.clear();
        }

      private:
        void Record(void* oldBlock, void* newBlock, sizet newSize)
        {
            const std::scoped_lock lock(m_Mutex);
            i64 oldSize = 0;
            {
                // A guard, not a flag cleared by hand: a throwing insert would
                // otherwise leave counting off on this thread for good.
                const TGuardValue<bool> inside(t_InsideCounter, true);
                if (const auto it = m_Sizes.find(oldBlock); oldBlock && it != m_Sizes.end())
                {
                    oldSize = it->second;
                    m_Sizes.erase(it);
                }
                if (newBlock)
                    m_Sizes[newBlock] = static_cast<i64>(newSize);
            }
            if (s_Counters.Active)
                s_Counters.Moved(oldSize, newBlock ? static_cast<i64>(newSize) : 0);
        }

        FMalloc* m_Inner;
        std::mutex m_Mutex;
        std::unordered_map<void*, i64> m_Sizes;
    };

    // The same bookkeeping for operator new, which keeps no size of its own on
    // every platform either. A block from before the pass is not in the table
    // and counts as zero when it is freed: subtracting it took Live below zero,
    // so a row that frees old nodes and makes new ones reported a peak of zero.
    class CountedNewBlocks
    {
      public:
        void Added(void* block, i64 size)
        {
            {
                const std::scoped_lock lock(m_Mutex);
                const TGuardValue<bool> inside(t_InsideCounter, true);
                m_Sizes[block] = size;
            }
            s_Counters.Moved(0, size);
        }

        void Freed(void* block)
        {
            i64 size = 0;
            {
                const std::scoped_lock lock(m_Mutex);
                const TGuardValue<bool> inside(t_InsideCounter, true);
                if (const auto it = m_Sizes.find(block); it != m_Sizes.end())
                {
                    size = it->second;
                    m_Sizes.erase(it);
                }
            }
            if (size > 0)
                s_Counters.Moved(size, 0);
        }

        // Drop the blocks of the previous pass, as CountingMalloc::ForgetBlocks.
        void Forget()
        {
            const std::scoped_lock lock(m_Mutex);
            const TGuardValue<bool> inside(t_InsideCounter, true);
            m_Sizes.clear();
        }

      private:
        std::mutex m_Mutex;
        std::unordered_map<void*, i64> m_Sizes;
    };

    // Made by the first AllocationPass, before counting starts, so operator new
    // never constructs it. Never destroyed: operator delete runs at exit too.
    CountedNewBlocks& NewBlocks()
    {
        static auto* const s_Blocks = new CountedNewBlocks();
        return *s_Blocks;
    }

    // Counts everything allocated between its construction and destruction.
    class AllocationPass
    {
      public:
        AllocationPass()
            : m_Previous(EngineAllocator())
        {
            // Never destroyed: a worker may still be inside it after the pass.
            static auto* const s_Proxy = new CountingMalloc(m_Previous);
            s_Proxy->ForgetBlocks();
            NewBlocks().Forget();
            Private::AtomicStoreGMalloc(s_Proxy);
            s_Counters.Reset();
            s_Counters.Active = true;
        }

        ~AllocationPass()
        {
            s_Counters.Active = false;
            Private::AtomicStoreGMalloc(m_Previous);
        }

        AllocationPass(const AllocationPass&) = delete;
        AllocationPass& operator=(const AllocationPass&) = delete;

      private:
        // FMemory creates its allocator on first use, which a filtered run may
        // not have reached before the first pass.
        static FMalloc* EngineAllocator()
        {
            FMemory::Free(FMemory::Malloc(1));
            return Private::AtomicLoadGMalloc();
        }

        FMalloc* m_Previous;
    };

    // ---- Measuring ------------------------------------------------------------

    // Everything a workload computes ends up here, so none of it is optimised away.
    std::atomic<u64> s_Sink = 0;

    using BenchClock = std::chrono::steady_clock;

    void PrintHeader(const char* workload)
    {
#if defined(NDEBUG)
        const char* config = "optimised";
#else
        const char* config = "DEBUG, times are not comparable";
#endif
#if defined(OLO_TESTS_COUNT_OPERATOR_NEW)
        const char* counted = "FMemory + operator new";
#else
        const char* counted = "FMemory only";
#endif
        std::printf("\n[%s] build: %s; allocations counted: %s\n", workload, config, counted);
        std::printf("%-34s %-10s %7s %12s %12s %12s %14s %14s\n", "row", "kind", "size", "median ns/op", "min ns/op",
                    "allocs/run", "bytes/run", "peak bytes");
    }

    // `make` builds a fresh state for every sample and is not timed. `run` does
    // `operations` operations on it. Anything `run` leaves in the state is
    // destroyed after the clock has stopped.
    template<typename Make, typename Run>
    void Measure(const char* row, const char* kind, u32 size, u64 operations, Make&& make, Run&& run)
    {
        constexpr u32 kWarmup = 3;
        constexpr u32 kSamples = 31;
        std::vector<f64> samples;
        samples.reserve(kSamples);
        for (u32 i = 0; i < kWarmup + kSamples; ++i)
        {
            auto state = make();
            const auto start = BenchClock::now();
            run(state);
            const auto stop = BenchClock::now();
            if (i >= kWarmup)
                samples.push_back(std::chrono::duration<f64, std::nano>(stop - start).count() / static_cast<f64>(operations));
        }
        std::ranges::sort(samples);

        i64 calls = 0;
        i64 bytes = 0;
        i64 peak = 0;
        {
            auto state = make();
            const AllocationPass pass;
            run(state);
            calls = s_Counters.Calls;
            bytes = s_Counters.Bytes;
            peak = s_Counters.Peak;
        }

        std::printf("%-34s %-10s %7u %12.2f %12.2f %12lld %14lld %14lld\n", row, kind, size, samples[kSamples / 2],
                    samples.front(), static_cast<long long>(calls), static_cast<long long>(bytes),
                    static_cast<long long>(peak));
        std::fflush(stdout);
    }

    // The names MaterialAsset reads and writes.
    const std::string& AlbedoName()
    {
        static const std::string s_Name = "u_MaterialUniforms.AlbedoColor";
        return s_Name;
    }

    const std::vector<std::string>& FloatNames()
    {
        static const std::vector<std::string> s_Names = { "u_MaterialUniforms.Metalness", "u_MaterialUniforms.Roughness",
                                                          "u_MaterialUniforms.Emission" };
        return s_Names;
    }

    // What Material::CreatePBR stores: one vec3 and three floats.
    void SetPbrUniforms(Material& material, f32 value)
    {
        material.Set(AlbedoName(), glm::vec3(value));
        for (const std::string& name : FloatNames())
            material.Set(name, value);
    }

    std::vector<Ref<Material>> MakeMaterials(u32 count)
    {
        std::vector<Ref<Material>> materials;
        materials.reserve(count);
        for (u32 i = 0; i < count; ++i)
        {
            materials.push_back(Ref<Material>::Create());
            SetPbrUniforms(*materials.back(), static_cast<f32>(i));
        }
        return materials;
    }

    // Fixed seed: every build and every sample visits the same IDs in one order.
    std::vector<UUID> MakeIds(u32 count)
    {
        std::mt19937_64 random(2162);
        std::vector<UUID> ids;
        ids.reserve(count);
        for (u32 i = 0; i < count; ++i)
            ids.emplace_back(random());
        return ids;
    }

    // Half the entities are children of the entity created before them, so
    // composing world transforms looks parents and children up.
    Ref<Scene> MakeScene(const std::vector<UUID>& ids)
    {
        Ref<Scene> scene = Scene::Create();
        Entity previous;
        for (sizet i = 0; i < ids.size(); ++i)
        {
            Entity entity = scene->CreateEntityWithUUID(ids[i], "Entity");
            if (i % 2 == 1)
                entity.SetParent(previous);
            previous = entity;
        }
        return scene;
    }

    struct SceneState
    {
        Ref<Scene> Source;
        Ref<Scene> Result;
    };
} // namespace

#if defined(OLO_TESTS_COUNT_OPERATOR_NEW)
// The remaining forms (arrays, nothrow, sized delete) forward to these two. The
// blocks are plain malloc blocks, so memory handed over by the C++ runtime's own
// DLL can still be freed here.
namespace
{
    i64 BlockSize(void* block)
    {
#if defined(_WIN32)
        return static_cast<i64>(_msize(block));
#else
        return static_cast<i64>(malloc_usable_size(block));
#endif
    }
} // namespace

void* operator new(std::size_t size)
{
    void* block = std::malloc(size ? size : 1);
    if (!block)
        throw std::bad_alloc();
    if (s_Counters.Active && !t_InsideCounter)
        NewBlocks().Added(block, BlockSize(block));
    return block;
}

void operator delete(void* block) noexcept
{
    if (block && s_Counters.Active && !t_InsideCounter)
        NewBlocks().Freed(block);
    std::free(block);
}
#endif

// Uniforms are set when a material is made, read by name for asset thumbnails
// and by the serializer, and copied with every by-value Material.
TEST(AssociativeWorkloadBenchmark, DISABLED_MaterialLookup)
{
    PrintHeader("material lookup");
    std::printf("sizeof(Material) = %zu\n", sizeof(Material));
    for (const u32 count : { 1u, 64u, 512u })
    {
        const u32 passes = 4096u / count;
        Measure(
            "read 4 uniforms", "production", count, u64{ passes } * count * 4,
            [&]
            { return MakeMaterials(count); },
            [&](const std::vector<Ref<Material>>& materials)
            {
                f32 sum = 0.0f;
                for (u32 pass = 0; pass < passes; ++pass)
                {
                    for (const auto& material : materials)
                    {
                        sum += material->GetVector3(AlbedoName()).x;
                        for (const std::string& name : FloatNames())
                            sum += material->GetFloat(name);
                    }
                }
                s_Sink += static_cast<u64>(sum);
            });
        Measure(
            "overwrite 4 uniforms", "production", count, u64{ passes } * count * 4,
            [&]
            { return MakeMaterials(count); },
            [&](std::vector<Ref<Material>>& materials)
            {
                for (u32 pass = 0; pass < passes; ++pass)
                    for (auto& material : materials)
                        SetPbrUniforms(*material, static_cast<f32>(pass));
            });
    }

    constexpr u32 kMade = 512;
    Measure(
        "make material, set 4 uniforms", "production", 4, kMade,
        []
        {
            std::vector<Ref<Material>> materials;
            materials.reserve(kMade);
            return materials;
        },
        [](std::vector<Ref<Material>>& materials)
        {
            for (u32 i = 0; i < kMade; ++i)
            {
                materials.push_back(Ref<Material>::Create());
                SetPbrUniforms(*materials.back(), 1.0f);
            }
        });

    struct CopyState
    {
        Ref<Material> Source;
        std::vector<Material> Copies;
    };
    for (const u32 uniforms : { 0u, 4u })
    {
        Measure(
            "copy material by value", "production", uniforms, kMade,
            [&]
            {
                CopyState state;
                state.Source = Ref<Material>::Create();
                if (uniforms > 0)
                    SetPbrUniforms(*state.Source, 1.0f);
                state.Copies.reserve(kMade);
                return state;
            },
            [](CopyState& state)
            {
                for (u32 i = 0; i < kMade; ++i)
                    state.Copies.push_back(*state.Source);
            });
    }
}

// 8 is the median authored scene, 412 the largest one, 10,000 a stress size.
TEST(AssociativeWorkloadBenchmark, DISABLED_SceneCopyAndEntityIndex)
{
    PrintHeader("scene copying");
    for (const u32 count : { 8u, 412u, 10'000u })
    {
        const auto ids = MakeIds(count);
        auto shuffled = ids;
        std::ranges::shuffle(shuffled, std::mt19937_64(7));
        const auto absent = [&]
        {
            std::mt19937_64 random(99);
            std::vector<UUID> result;
            for (u32 i = 0; i < count; ++i)
                result.emplace_back(random());
            return result;
        }();
        const auto make = [&]
        { return SceneState{ MakeScene(ids), nullptr }; };

        Measure("Scene::Copy, per entity", "production", count, count, make,
                [](SceneState& state)
                { state.Result = Scene::Copy(state.Source); });

        const u32 passes = std::max(1u, 20'000u / count);
        const auto lookup = [&](const std::vector<UUID>& wanted)
        {
            return [&wanted, passes](SceneState& state)
            {
                u64 found = 0;
                for (u32 pass = 0; pass < passes; ++pass)
                    for (const UUID id : wanted)
                        found += state.Source->TryGetEntityWithUUID(id).has_value() ? 1u : 0u;
                s_Sink += found;
            };
        };
        Measure("find entity by UUID", "production", count, u64{ passes } * count, make, lookup(shuffled));
        Measure("find entity by UUID, absent", "production", count, u64{ passes } * count, make, lookup(absent));
        Measure("PropagateWorldTransforms", "production", count, count, make,
                [](SceneState& state)
                { state.Source->PropagateWorldTransforms(); });

        // The index alone, as Scene::Copy and entity creation use it: filled
        // one by one from empty, with no size announced.
        using IndexState = TBenchMap<UUID, entt::entity>;
        Measure(
            "fill the index", "replay", count, count, []
            { return IndexState{}; },
            [&](IndexState& index)
            {
                for (u32 i = 0; i < count; ++i)
                    Insert(index, ids[i], static_cast<entt::entity>(i));
            });
        const auto filled = [&]
        {
            IndexState index;
            for (u32 i = 0; i < count; ++i)
                Insert(index, ids[i], static_cast<entt::entity>(i));
            return index;
        };
        // One lookup per component of a type, in creation order: CopyComponent.
        Measure("look the index up", "replay", count, u64{ passes } * count, filled,
                [&](IndexState& index)
                {
                    u64 sum = 0;
                    for (u32 pass = 0; pass < passes; ++pass)
                        for (const UUID id : ids)
                            sum += static_cast<u64>(*Lookup(index, id));
                    s_Sink += sum;
                });
        // Destroy one entity, spawn another: the index stays at one size.
        Measure("erase one, insert one", "replay", count, count, filled,
                [&](IndexState& index)
                {
                    for (u32 i = 0; i < count; ++i)
                    {
                        Erase(index, shuffled[i]);
                        Insert(index, absent[i], static_cast<entt::entity>(i));
                    }
                });
    }
}

// Scene::ProcessSnowDeformers: each deformer finds its previous position and
// writes the new one, or adds it when it is new. 2 is the most in any scene.
TEST(AssociativeWorkloadBenchmark, DISABLED_SnowDeformation)
{
    PrintHeader("snow deformation");
    using History = TBenchMap<u64, glm::vec3>;
    for (const u32 count : { 2u, 64u, 1024u })
    {
        const auto ids = MakeIds(count);
        const u32 ticks = std::max(16u, 8192u / count);
        const auto tick = [&](History& history, f32 time)
        {
            f32 speed = 0.0f;
            for (const UUID id : ids)
            {
                const u64 key = id;
                const glm::vec3 position(time, 0.0f, static_cast<f32>(key & 0xFFu));
                if (glm::vec3* previous = Lookup(history, key))
                {
                    speed += position.x - previous->x;
                    *previous = position;
                }
                else
                {
                    FindOrInsert(history, key, glm::vec3(position));
                }
            }
            s_Sink += static_cast<u64>(speed);
        };
        const auto warm = [&]
        {
            History history;
            tick(history, 0.0f);
            return history;
        };

        Measure(
            "first tick, per deformer", "replay", count, count, []
            { return History{}; },
            [&](History& history)
            { tick(history, 0.0f); });
        Measure("later ticks, per deformer", "replay", count, u64{ ticks } * count, warm,
                [&](History& history)
                {
                    for (u32 i = 1; i <= ticks; ++i)
                        tick(history, static_cast<f32>(i));
                });
        // Scene::RebaseOrigin.
        Measure("shift every position", "replay", count, u64{ ticks } * count, warm,
                [&](History& history)
                {
                    for (u32 i = 0; i < ticks; ++i)
                        for (auto& [id, position] : history)
                            position += glm::vec3(1.0f, 0.0f, -1.0f);
                });
    }
}

// BoatWakeSystem::OnUpdate: find or add the boat's trail, then read the last
// pose, push one and look eight ages up. The value is about 11 KB, so here the
// container's cost is in creating and moving values, not in finding them.
TEST(AssociativeWorkloadBenchmark, DISABLED_BoatWakes)
{
    PrintHeader("boat wakes");
    std::printf("sizeof(BoatWakeTrail) = %zu\n", sizeof(BoatWakeTrail));
    using History = TBenchMap<u64, BoatWakeTrail>;
    constexpr f32 kStep = 1.0f / 60.0f;
    for (const u32 count : { 2u, 8u, 64u })
    {
        const auto ids = MakeIds(count);
        const auto tick = [&](History& history, u32 index)
        {
            const f32 now = static_cast<f32>(index) * kStep;
            f32 sum = 0.0f;
            for (const UUID id : ids)
            {
                const u64 key = id;
                BoatWakeTrail& trail = FindOrInsert(history, key, BoatWakeTrail{});
                sum += trail.At(0).m_WorldXZ.x;
                BoatWakeSample sample;
                sample.m_WorldXZ = { now, 0.0f };
                sample.m_TimeSeconds = now;
                sample.m_Valid = true;
                trail.Push(sample);
                for (u32 i = 0; i < BoatWakeSystem::kArmAgeSamples; ++i)
                {
                    const f32 t = static_cast<f32>(i) / static_cast<f32>(BoatWakeSystem::kArmAgeSamples - 1u);
                    const f32 age = BoatWakeSystem::kArmAgeMinSeconds +
                                    t * (BoatWakeSystem::kArmAgeMaxSeconds - BoatWakeSystem::kArmAgeMinSeconds);
                    sum += trail.AtAge(now, age).m_WorldXZ.x;
                }
            }
            s_Sink += static_cast<u64>(sum);
        };
        const auto underWay = [&]
        {
            History history;
            for (u32 i = 0; i < 240; ++i)
                tick(history, i);
            return history;
        };

        Measure(
            "first tick, per boat", "replay", count, count, []
            { return History{}; },
            [&](History& history)
            { tick(history, 0); });
        constexpr u32 kTicks = 60;
        Measure("later ticks, per boat", "replay", count, u64{ kTicks } * count, underWay,
                [&](History& history)
                {
                    for (u32 i = 0; i < kTicks; ++i)
                        tick(history, 240 + i);
                });
        Measure("find the trail only", "replay", count, u64{ kTicks } * 100 * count, underWay,
                [&](History& history)
                {
                    u64 samples = 0;
                    for (u32 i = 0; i < kTicks * 100; ++i)
                        for (const UUID id : ids)
                            samples += Lookup(history, static_cast<u64>(id))->Count();
                    s_Sink += samples;
                });
    }
}
