#pragma once

// The cooked ambient depth (#1815) of a test-grown coat, baked once per process.
//
// WHY: the horse and fox fixtures grow their coats in SetUp, and every case
// re-ran GroomLodBuilder::BakeAmbientDepth on them: 3 + 5 s for the horses and
// ~19 s for the fox's two coats on the AMD runner, in every case of
// GroomAnimalsAcceptanceEvidenceTest and FoxCoatEvidenceTest -- about five
// minutes of the nightly, which went over its suite budget (#1926). The bake is
// a function of the groom (GroomAmbientDepth.TheCookIsAFunctionOfTheGroom), so
// the second fixture to grow the SAME coat attaches the first one's codes
// through GroomLodBuilder::AttachAmbientDepth, the same validation the bake
// ends in.
//
// THE KEY IS THE GROOM, not the subject's name: its cooked bytes and its
// points and widths in their own order (the codes are per point, in that
// order). A case that grows a coat differently gets its own bake.

#include "OloEngine/Groom/GroomAmbientDepth.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Groom/GroomLodBuilder.h"

#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace OloEngine::Tests
{
    struct CachedAmbientDepthBake
    {
        GroomAmbientDepth::BakeStats Stats;
        /// True when this call attached a bake an earlier fixture cooked.
        bool FromCache = false;
    };

    /// BakeAmbientDepth with the default settings, or the codes an earlier
    /// call in this process baked for a byte-identical groom. False with a
    /// named reason on either path's failure, the groom unchanged.
    [[nodiscard]] inline bool BakeAmbientDepthOnce(GroomAsset& groom, CachedAmbientDepthBake& out,
                                                   std::string& outReason)
    {
        struct Entry
        {
            TArray<GroomAmbientDepth::Code> Codes;
            GroomAmbientDepth::BakeStats Stats;
        };
        // Keyed by the cooked bytes' hash and the points' and widths' in their
        // own order: a collision of all three 64-bit hashes is not a case the
        // fixtures can make.
        using Key = std::tuple<u64, u64, u64>;
        static std::map<Key, Entry> s_Bakes;

        std::vector<u8> cooked;
        if (!GroomCooker::CookToBytes(groom, cooked, outReason))
        {
            return false;
        }
        const std::vector<glm::vec3>& points = groom.GetPoints();
        const std::vector<f32>& widths = groom.GetPointWidths();
        const Key key{ GroomCooker::HashSourceBytes(cooked.data(), cooked.size()),
                       GroomCooker::HashSourceBytes(points.data(), points.size() * sizeof(glm::vec3)),
                       GroomCooker::HashSourceBytes(widths.data(), widths.size() * sizeof(f32)) };

        if (const auto found = s_Bakes.find(key); found != s_Bakes.end())
        {
            if (!GroomLodBuilder::AttachAmbientDepth(groom, found->second.Codes, outReason))
            {
                return false;
            }
            out.Stats = found->second.Stats;
            out.FromCache = true;
            return true;
        }

        GroomAmbientDepth::BakeStats stats;
        if (!GroomLodBuilder::BakeAmbientDepth(groom, GroomAmbientDepth::BakeSettings{}, outReason, &stats))
        {
            return false;
        }
        s_Bakes.emplace(key, Entry{ groom.GetPointAmbientDepth(), stats });
        out.Stats = stats;
        out.FromCache = false;
        return true;
    }
} // namespace OloEngine::Tests
