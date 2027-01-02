#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <array>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class ContentDatabase;
    class FArchive;
    class GameModuleRegistry;
    class Scene;
    class TerrainData;
} // namespace OloEngine

namespace Kestrel::PisteNetwork
{
    using Id = u64;
    inline constexpr u32 kTrailMinimumWidthCm = 400; // EXP-05 proposal for constructed runs.
    inline constexpr sizet kMaxCorridorSamples = 128;
    inline constexpr sizet kMaxPisteSegments = 256;
    inline constexpr sizet kPisteNameStorage = 128;
    inline constexpr sizet kRatingIdStorage = 129; // Content IDs allow 128 bytes plus the terminator.

    // World centimetres, with X/Z on the ground plane. Fixed units keep endpoint
    // identity and save/digest encoding independent of terrain and compiler.
    struct Point
    {
        i32 X = 0;
        i32 Z = 0;
        auto operator==(const Point&) const -> bool = default;
    };

    struct Sample
    {
        Point Position;
        i32 Height = 0;
        u32 Width = 0;
    };

    enum class NodeKind : u8
    {
        Junction,
        LiftStation,
        Access,
        Inserted // a junction between two points of an older piste, with a point of its own on it
    };

    struct Node
    {
        Id Key = 0;
        Point Position;
        NodeKind Kind = NodeKind::Junction;
        // Zero leaves availability to the operational provider.
        u64 ConstructionObject = 0;
    };

    struct Link
    {
        Id Key = 0;
        Id From = 0;
        Id To = 0;
        u32 TravelSeconds = 0;
        u32 Capacity = 0;
        u64 ConstructionObject = 0;
    };

    struct CorridorEdit
    {
        Link Edge;
        u32 SampleCount = 0;
        std::array<Sample, kMaxCorridorSamples> Samples{};
    };

    struct PisteEdit
    {
        Id Key = 0;
        u32 SegmentCount = 0;
        std::array<Id, kMaxPisteSegments> Segments{};
        std::array<char, kPisteNameStorage> Name{};
        std::array<char, kRatingIdStorage> Assessed{};
        std::array<char, kRatingIdStorage> Advertised{};
        std::array<char, kRatingIdStorage> Current{};
    };

    enum class ElementKind : u8
    {
        Node,
        Segment,
        Piste
    };

    struct Removal
    {
        Id Key = 0;
        ElementKind Kind = ElementKind::Node;
    };

    struct TrafficEdit
    {
        Id Segment = 0;
        u32 Occupancy = 0;
    };

    inline constexpr std::string_view kEditNode = "Kestrel.PisteNetwork.EditNode";
    inline constexpr std::string_view kEditCorridor = "Kestrel.PisteNetwork.EditCorridor";
    inline constexpr std::string_view kEditLift = "Kestrel.PisteNetwork.EditLift";
    inline constexpr std::string_view kEditPiste = "Kestrel.PisteNetwork.EditPiste";
    inline constexpr std::string_view kRemove = "Kestrel.PisteNetwork.Remove";
    inline constexpr std::string_view kSetTraffic = "Kestrel.PisteNetwork.SetTraffic";

    struct Corridor
    {
        Link Edge;
        OloEngine::TArray<Sample> Samples;
    };

    struct NamedPiste
    {
        Id Key = 0;
        OloEngine::TArray<Id> Segments;
        OloEngine::FString Name;
        OloEngine::FString Assessed;
        OloEngine::FString Advertised;
        OloEngine::FString Current;
    };

    enum class SegmentKind : u8
    {
        Ski,
        Lift
    };

    struct Segment
    {
        Id From = 0;
        Id To = 0;
        u32 TravelSeconds = 0;
        u32 Capacity = 0;
        SegmentKind Kind = SegmentKind::Ski;
        u64 ConstructionObject = 0;
        auto operator==(const Segment&) const -> bool = default;
    };

    struct Adjacency
    {
        std::set<Id> Incoming;
        std::set<Id> Outgoing;
        auto operator==(const Adjacency&) const -> bool = default;
    };

    struct Graph
    {
        std::map<Id, Adjacency> Nodes;
        std::map<Id, Segment> Segments;
        auto operator==(const Graph&) const -> bool = default;
    };

    enum class Availability : u8
    {
        Open,
        Closed,
        TestRun
    };

    struct OperatingWindow
    {
        Availability State = Availability::Open;
        // An edge may be used if the traversal completes by this instant.
        u64 OpenThrough = std::numeric_limits<u64>::max();
    };

    // Game-thread snapshot. The provider returns a consistent answer throughout
    // a query. Its lifecycle/operational state belongs to the provider.
    using AvailabilityProvider = std::function<OperatingWindow(ElementKind, Id)>;

    struct RouteRequest
    {
        Id From = 0;
        Id To = 0;
        u64 Departure = 0;
        u64 ArriveBy = std::numeric_limits<u64>::max();
    };

    struct QueryWork
    {
        u64 SettledNodes = 0;
        u64 ExaminedEdges = 0;
    };

    struct Path
    {
        u64 Arrival = 0;
        OloEngine::TArray<Id> Segments;
    };

    struct SegmentTotals
    {
        u64 Segments = 0;
        u64 Capacity = 0;
        u64 Occupancy = 0;
    };

    enum class GeometryReason : u8
    {
        BelowMinimumWidth,
        AboveMaximumGradient,
        UnjoinedIntersection,
        DanglingEnd,
        MissingRatingRule,
        InvalidMinimumWidth,
        InvalidCorridor
    };

    struct GeometryIssue
    {
        GeometryReason Reason;
        Id Segment = 0;
        Id Other = 0; // the other segment or the dangling node, where applicable
        u32 SampleIndex = 0;
    };

    [[nodiscard]] std::string_view Describe(GeometryReason reason);
    // Sample an authoritative field in its supplied world rectangle. The caller
    // chooses profile points and widths at authoring time. No scene LOD lookup.
    [[nodiscard]] std::optional<i32> SampleHeight(const OloEngine::TerrainData& terrain, Point position,
                                                  Point origin, Point extent, f32 heightScaleMetres);

    // A lift's two stations and its directed segment from the bottom station to
    // the top, added as one edit: what the lift tool (#1741) builds with a line.
    struct LiftLineEdit
    {
        Node Bottom;
        Node Top;
        Link Line;
    };

    // A named piste measured again on changed ground (#2157): its samples' new
    // heights and the rating they give it. Its route, widths, times and capacities
    // do not depend on the ground.
    struct PisteFit
    {
        Id Piste = 0;
        OloEngine::TArray<i32> Heights; // centimetres, every section's samples in turn
        OloEngine::FString Assessed;
    };
} // namespace Kestrel::PisteNetwork

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::PisteNetwork::PisteFit>
    {
        using Fit = Kestrel::PisteNetwork::PisteFit;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Fit::Heights)> && TIsTriviallyRelocatable_V<decltype(Fit::Assessed)>;
    };
} // namespace OloEngine

namespace Kestrel::PisteNetwork
{
    class Network;
    // The IDs a new lift line takes: the next free node IDs (bottom, then top)
    // and the next free segment ID, after every one in the network.
    void AssignLiftLineIds(const Network* network, LiftLineEdit& edit);
    // Checks the edit against the scene's network (both stations new, the segment
    // new, every binding a present record, the segment's to a lift-kind one),
    // then adds it. Empty on success; otherwise the reason, and nothing changed.
    [[nodiscard]] std::string_view CheckLiftLine(const OloEngine::Scene& scene, const LiftLineEdit& edit);
    [[nodiscard]] std::string_view AddLiftLine(OloEngine::Scene& scene, const LiftLineEdit& edit);
    // Takes back a lift line AddLiftLine just added, in the same command, when a
    // later step of that command refuses: its segment, then its two stations.
    // An end of a piste that stands on its own since its lift is gone, at this very place: what a new
    // station here takes over. Zero where there is none.
    [[nodiscard]] Id FreeEndAt(const OloEngine::Scene& scene, Point at);
    void RemoveLiftLine(OloEngine::Scene& scene, const LiftLineEdit& edit);

    class Network
    {
      public:
        [[nodiscard]] const Graph& GetGraph() const
        {
            return m_Graph;
        }
        [[nodiscard]] Graph BuildGraph() const;
        [[nodiscard]] const std::map<Id, Node>& GetNodes() const
        {
            return m_Nodes;
        }
        [[nodiscard]] const std::map<Id, Corridor>& GetCorridors() const
        {
            return m_Corridors;
        }
        [[nodiscard]] const std::map<Id, NamedPiste>& GetPistes() const
        {
            return m_Pistes;
        }
        [[nodiscard]] u32 Occupancy(Id segment) const;
        [[nodiscard]] SegmentTotals Totals(std::span<const Id> pistes) const;

        [[nodiscard]] std::optional<u64> FindArrival(const RouteRequest& request, const AvailabilityProvider& availability = {},
                                                     QueryWork* work = nullptr) const;
        [[nodiscard]] std::optional<Path> FindPath(const RouteRequest& request, const AvailabilityProvider& availability = {},
                                                   QueryWork* work = nullptr) const;
        [[nodiscard]] OloEngine::TArray<Id> FindStranded(std::span<const Id> occupied, Id safeNode, u64 now, u64 arriveBy,
                                                         const AvailabilityProvider& availability = {}) const;

        // Geometry reports guide authoring. Structural edits have their own
        // validation, so incomplete networks can be built over several commands.
        [[nodiscard]] OloEngine::TArray<GeometryIssue> ValidatePiste(Id piste, u32 minimumWidthCm,
                                                                     const OloEngine::ContentDatabase& rules) const;
        [[nodiscard]] OloEngine::TArray<GeometryIssue> PreviewCorridor(const CorridorEdit& corridor, u32 minimumWidthCm,
                                                                       std::string_view assessedRule,
                                                                       const OloEngine::ContentDatabase& rules) const;
        void Digest(OloEngine::CanonicalHasher& hasher) const;

      private:
        friend void RegisterNetwork(OloEngine::GameModuleRegistry& registry);
        friend struct TrailDraft;
        friend void CommitFits(OloEngine::Scene& scene, const OloEngine::TArray<PisteFit>& fits);
        friend std::string_view CheckLiftLine(const OloEngine::Scene& scene, const LiftLineEdit& edit);
        friend std::string_view AddLiftLine(OloEngine::Scene& scene, const LiftLineEdit& edit);
        friend void RemoveLiftLine(OloEngine::Scene& scene, const LiftLineEdit& edit);
        void Serialize(OloEngine::FArchive& archive);
        [[nodiscard]] std::string_view Check(const Node& node) const;
        [[nodiscard]] std::string_view Check(const CorridorEdit& corridor) const;
        [[nodiscard]] std::string_view CheckLift(const Link& lift) const;
        [[nodiscard]] std::string_view Check(const PisteEdit& piste) const;
        [[nodiscard]] std::string_view Check(const Removal& removal) const;
        [[nodiscard]] std::string_view Check(const TrafficEdit& traffic) const;
        [[nodiscard]] std::string_view CheckLink(const Link& link, SegmentKind kind) const;
        [[nodiscard]] bool UsedByPiste(Id segment) const;

        void Apply(const Node& node);
        void Apply(const CorridorEdit& corridor);
        void ApplyLift(const Link& lift);
        void Apply(const PisteEdit& piste);
        void Apply(const Removal& removal);
        void Apply(const TrafficEdit& traffic);
        void EraseSegment(Id key);
        void ValidateGeometry(const Corridor& corridor, u32 minimumWidthCm, OloEngine::TArray<GeometryIssue>& issues) const;
        [[nodiscard]] std::optional<u64> Search(const RouteRequest& request, const AvailabilityProvider& availability,
                                                std::map<Id, Id>* predecessors, QueryWork* work) const;

        std::map<Id, Node> m_Nodes;
        std::map<Id, Corridor> m_Corridors;
        std::map<Id, Link> m_Lifts;
        std::map<Id, NamedPiste> m_Pistes;
        std::map<Id, u32> m_Occupancy;
        Graph m_Graph;
    };

    // Publishes the fits of one construction change. A piste skied at its assessed
    // rating keeps doing so.
    void CommitFits(OloEngine::Scene& scene, const OloEngine::TArray<PisteFit>& fits);

    [[nodiscard]] const Network* Find(const OloEngine::Scene& scene);
    // Check both ends of a removed connection, skipping its ID if the
    // pending removal is still in the graph.
    [[nodiscard]] std::string_view CheckTrailJunctions(const OloEngine::Scene& scene, const Network& network, Id from, Id to, Id removing = 0);
    // A segment's part of its piste, as shares of the piste's length from the top.
    struct Stretch
    {
        Id Segment = 0;
        Id End = 0; // the node it ends at
        f64 From = 0.0;
        f64 To = 0.0;
    };
    // Shares this close are the same place: a join between two points bends the line by a centimetre at most.
    inline constexpr f64 kSameShare = 1.0e-4;
    [[nodiscard]] bool SameStretch(const Stretch& a, const Stretch& b);
    // The stretch of `parts` at that share of the piste.
    [[nodiscard]] const Stretch& StretchAt(const OloEngine::TArray<Stretch>& parts, f64 share);
    // Publish a fully validated draft at the same command point as its site and ledger. Guests and
    // the patrol follow a piste that a junction split, or that is whole again.
    void CommitTrail(OloEngine::Scene& scene, Network&& network);
    // Changes with every network edit and load; 0 without a network.
    [[nodiscard]] u64 RevisionOf(const OloEngine::Scene& scene);

    // Combine persistent construction bindings and an optional operational
    // snapshot. Reuse the result across queries until the network, lifecycle,
    // or operational snapshot changes. The result owns its captured windows.
    [[nodiscard]] AvailabilityProvider MakeAvailabilitySnapshot(const OloEngine::Scene& scene, const Network& network,
                                                                const AvailabilityProvider& operations = {});
    void RegisterNetwork(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteNetwork
