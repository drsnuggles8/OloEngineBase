// What the state digest costs at the slice's population (issue #1841, AUD-21:
// at least 20 000 simulated skiers). The plain run digests a 20 000-agent world
// once, so CI keeps the path working at that size. The timing run is opt-in,
// because a timing means nothing on a shared or busy machine:
//
//     set OLO_KESTREL_DIGEST_COST=1
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelDigestCost.*
//
// It prints min / median / p95 / max over many repetitions for three things:
//   1. StateDigest::Compute on a scene of 20 000 probe agents (the real path:
//      the ECS walk, the sort by entity id, and the hash);
//   2. the hash alone over the same 20 000 probe rows (20 bytes each);
//   3. the hash alone over 20 000 synthetic 64-byte rows, the size a skier's
//      authoritative state is expected to reach (position, velocity, intent,
//      fatigue, money, ...), to size the digest for the slice before skiers exist.
//   4. XXH64 and FNV-1a-64 alone over one 1.28 MB buffer.
// No assertion on the numbers (testing-architecture rule 5); the PR records them.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Hash.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kAgents = 20'000;

        void BuildAgents(Scene& scene)
        {
            for (u32 i = 0; i < kAgents; ++i)
            {
                // Ids in scrambled order, so the sort does real work as it will
                // with ids drawn for spawned skiers.
                const u64 id = 1'000'000ull + ((static_cast<u64>(i) * 7'919ull) % kAgents);
                Entity agent = scene.CreateEntityWithUUID(UUID(id), "Agent");
                auto& probe = agent.AddComponent<KestrelProbeComponent>();
                probe.Rate = static_cast<f32>(i % 97) * 0.5f;
                probe.Accumulated = static_cast<f32>(i) * 0.125f;
                probe.Ticks = i;
            }
            (void)Simulation::Ensure(scene);
        }

        struct Stats
        {
            f64 Min, Median, P95, Max;
        };

        Stats Measure(u32 repetitions, const std::function<void()>& body)
        {
            std::vector<f64> ms;
            ms.reserve(repetitions);
            body(); // warm caches and the scratch storage
            for (u32 r = 0; r < repetitions; ++r)
            {
                const auto start = std::chrono::steady_clock::now();
                body();
                ms.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count());
            }
            std::ranges::sort(ms);
            return { ms.front(), ms[ms.size() / 2], ms[(ms.size() * 95) / 100], ms.back() };
        }

        void Print(const char* what, const Stats& stats, u64 bytes)
        {
            std::printf("[KestrelDigestCost] %-46s min %.3f  median %.3f  p95 %.3f  max %.3f ms  (%llu bytes hashed)\n", what, stats.Min,
                        stats.Median, stats.P95, stats.Max, static_cast<unsigned long long>(bytes));
        }
    } // namespace

    using KestrelDigestCost = KestrelSceneTest;

    TEST_F(KestrelDigestCost, TwentyThousandAgentsDigestDeterministically)
    {
        BuildAgents(*m_Scene);
        const GameStateDigest first = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), first) << "a digest reads only";
        EXPECT_EQ(first.NaNCount, 0u);

        auto view = m_Scene->GetAllEntitiesWith<KestrelProbeComponent>();
        auto& one = view.get<KestrelProbeComponent>(*view.begin());
        ++one.Ticks;
        EXPECT_NE(StateDigest::Compute(*m_Scene), first) << "one agent of 20 000 changing changes the digest";
    }

    TEST_F(KestrelDigestCost, TimingAtTwentyThousandAgents)
    {
        if (!Env::Get("OLO_KESTREL_DIGEST_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_DIGEST_COST=1 for the timing run (Release build, quiet machine)";

        constexpr u32 kRepetitions = 300;
        // Every timed result is added in here and read after the measurements, so
        // an optimising build cannot drop the work it times.
        u64 sink = 0;
        BuildAgents(*m_Scene);
        Print("StateDigest::Compute, 20 000 probe agents", Measure(kRepetitions, [this, &sink]
                                                                   { sink += StateDigest::Compute(*m_Scene).Value; }),
              0);

        struct ProbeRow
        {
            u64 Id;
            f32 Rate, Accumulated;
            u32 Ticks;
        };
        std::vector<ProbeRow> probes(kAgents);
        for (u32 i = 0; i < kAgents; ++i)
            probes[i] = { 1'000'000ull + i, static_cast<f32>(i), static_cast<f32>(i) * 0.5f, i };
        u64 probeBytes = 0;
        const Stats probeStats = Measure(kRepetitions, [&]
                                         {
                                                                    CanonicalHasher hasher;
                                                                    for (const ProbeRow& row : probes)
                                                                    {
                                                                        hasher.WriteU64(row.Id);
                                                                        hasher.WriteF32(row.Rate);
                                                                        hasher.WriteF32(row.Accumulated);
                                                                        hasher.WriteU32(row.Ticks);
                                                                    }
                                                                    probeBytes = hasher.GetByteCount();
                                                                    sink += hasher.Finish(); });
        Print("hash only, 20 000 x 20-byte probe rows", probeStats, probeBytes);

        // 64 bytes: an id, 12 floats and two integers.
        std::vector<f32> floats(static_cast<sizet>(kAgents) * 12u);
        for (sizet i = 0; i < floats.size(); ++i)
            floats[i] = static_cast<f32>(i) * 0.01f;
        u64 skierBytes = 0;
        const Stats skierStats = Measure(kRepetitions, [&]
                                         {
                                                                              CanonicalHasher hasher;
                                                                              for (u32 i = 0; i < kAgents; ++i)
                                                                              {
                                                                                  hasher.WriteU64(1'000'000ull + i);
                                                                                  for (u32 f = 0; f < 12; ++f)
                                                                                      hasher.WriteF32(floats[static_cast<sizet>(i) * 12u + f]);
                                                                                  hasher.WriteU32(i);
                                                                                  hasher.WriteU32(i ^ 0x5Au);
                                                                              }
                                                                              skierBytes = hasher.GetByteCount();
                                                                              sink += hasher.Finish(); });
        Print("hash only, 20 000 x 64-byte synthetic skier rows", skierStats, skierBytes);

        // The hash function alone, over the same 1.28 MB as one buffer: XXH64
        // against the FNV-1a-64 the engine already had, which is why the digest
        // uses XXH64.
        std::vector<u8> raw(static_cast<sizet>(kAgents) * 64u);
        for (sizet i = 0; i < raw.size(); ++i)
            raw[i] = static_cast<u8>(i * 131u);
        const Stats xxhStats = Measure(kRepetitions, [&]
                                       { sink += Hash::XXH64(raw.data(), raw.size()); });
        Print("XXH64 over one 1.28 MB buffer", xxhStats, raw.size());
        const Stats fnvStats = Measure(kRepetitions, [&]
                                       { sink += Hash::FNV1a64(raw.data(), raw.size()); });
        Print("FNV-1a-64 over the same buffer", fnvStats, raw.size());
        EXPECT_NE(sink, 0u); // reads every timed result
    }
} // namespace Kestrel::Tests
