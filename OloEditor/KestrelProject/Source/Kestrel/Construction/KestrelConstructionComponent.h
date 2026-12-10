#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <glm/glm.hpp>
#include <memory>
#include <optional>

namespace Kestrel::Construction
{
    struct GroundCache;
    std::shared_ptr<GroundCache> CreateGroundCache();

    struct ParcelRootPosition
    {
        glm::vec3 Authored{ 0.0f };
        glm::vec3 Rebased{ 0.0f };
    };

    enum class Lifecycle : u8
    {
        Red,
        Yellow,
        Green,
    };

    enum Closure : u32
    {
        Daily = 1u << 0,
        Weather = 1u << 1,
        Safety = 1u << 2,
    };
    inline constexpr u32 kClosureMask = Daily | Weather | Safety;
    inline constexpr u64 kFirstAsset = 1850ull << 48;

    struct SiteUse
    {
        u64 Support = 0;
        u64 TerrainSource = 0;
        u64 ForestSource = 0;
    };

    struct ExistingFootprint
    {
        u64 EntityId;
        glm::vec3 Center;
        glm::vec3 Size;
    };

    struct Building
    {
        u64 Id = 0;
        u64 Asset = 0;
        OloEngine::FString Definition;
        glm::vec3 Center{ 0.0f };
        glm::vec3 Size{ 0.0f };
        i64 Paid = 0;
        u64 Parcel = 0;
        u64 RightHolder = 0;
        u64 Foundation = 0;
        SiteUse Uses;
        // Simulated second the building was last built: placed, redone or
        // replaced by a paid modification. Zero while it is undone.
        u64 BuiltAt = 0;
        u64 TestReadyAt = 0;
        u32 Closures = 0;
        Lifecycle Status = Lifecycle::Red;
        bool EverOpened = false;
        bool Present = true;
    };
} // namespace Kestrel::Construction

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::Building>
    {
        using Record = Kestrel::Construction::Building;
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(Record::Id)> && TIsTriviallyRelocatable_V<decltype(Record::Asset)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Definition)> && TIsTriviallyRelocatable_V<decltype(Record::Center)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Size)> && TIsTriviallyRelocatable_V<decltype(Record::Paid)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Parcel)> && TIsTriviallyRelocatable_V<decltype(Record::RightHolder)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Foundation)> && TIsTriviallyRelocatable_V<decltype(Record::Uses)> &&
            TIsTriviallyRelocatable_V<decltype(Record::BuiltAt)> && TIsTriviallyRelocatable_V<decltype(Record::TestReadyAt)> && TIsTriviallyRelocatable_V<decltype(Record::Closures)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Status)> && TIsTriviallyRelocatable_V<decltype(Record::EverOpened)> &&
            TIsTriviallyRelocatable_V<decltype(Record::Present)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // One authored construction site. The slice parcel is the prototype terrain;
    // the site claims and the history are runtime state, saved in the module block.
    struct KestrelConstructionComponent
    {
        u64 Parcel = 0; // Terrain entity of the parcel.
        u64 RightHolder = 1;
        u32 OpeningCapital = 0; // Whole currency units, like TestCost and DemolitionCost.
        u32 RefundBasisPoints = 10'000;
        u32 RecoveryBasisPoints = 0;
        u32 TestDurationSeconds = 60;
        u32 TestCost = 10;
        u32 DemolitionCost = 25;

        // An older checkpoint's visible boxes came without paid amounts or history.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Construction::ExistingFootprint> Existing;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Construction::Building> Buildings;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u64> Undo;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u64> Redo;
        OLO_SERIALIZE(Skip)
        u64 NextId = 1;
        OLO_SERIALIZE(Skip)
        u64 NextAsset = Construction::kFirstAsset;
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 ProjectedRevision = ~0ull;
        // The authorized terrain identity survives checkpoints. The decoded
        // heightfield cache comes from the current authored terrain source.
        OLO_SERIALIZE(Skip)
        bool GroundInitialized = false;
        OLO_SERIALIZE(Skip)
        std::optional<u64> TerrainFingerprint;
        // Rebasing f32 transforms can lose some authored precision. Keep the
        // exact source and its expected live representation across shifts.
        OLO_SERIALIZE(Skip)
        Construction::ParcelRootPosition TerrainRoot;
        OLO_SERIALIZE(Skip)
        std::shared_ptr<Construction::GroundCache> Ground = Construction::CreateGroundCache();
    };
} // namespace Kestrel
