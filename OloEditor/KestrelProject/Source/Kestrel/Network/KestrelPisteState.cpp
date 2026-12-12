#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <utility>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kSaveVersion = 2;
        constexpr u32 kMaxRecords = 1u << 20;
        // The engine's bound on what a module component's save block may carry.
        constexpr i64 kMaxSaveBytes = SaveGameSerializer::kMaxModuleComponentPayloadBytes;

        void EnforceSaveLimit(FArchive& ar)
        {
            if (!ar.IsError() && ar.Tell() > kMaxSaveBytes)
            {
                OLO_ERROR("[Kestrel.PisteNetwork] Network exceeds the host save component size limit.");
                ar.SetError();
            }
        }

        template<typename Map, typename Write>
        void WriteRecords(FArchive& ar, const Map& records, Write write)
        {
            if (ar.IsError())
                return;
            if (records.size() > kMaxRecords)
            {
                ar.SetError();
                return;
            }
            auto count = static_cast<u32>(records.size());
            ar << count;
            EnforceSaveLimit(ar);
            for (const auto& [id, value] : records)
            {
                if (ar.IsError())
                    return;
                write(id, value);
                EnforceSaveLimit(ar);
            }
        }

        template<typename Read>
        void ReadRecords(FArchive& ar, i64 minBytes, Read read)
        {
            if (ar.IsError())
                return;
            u32 count = 0;
            ar << count;
            const i64 length = ar.TotalSize();
            const i64 position = ar.Tell();
            if (ar.IsError() || count > kMaxRecords ||
                (length >= 0 && position >= 0 && (position > length || count * minBytes > length - position)))
            {
                ar.SetError();
                return;
            }
            for (u32 i = 0; i < count; ++i)
            {
                const bool valid = read();
                if (ar.IsError() || !valid)
                {
                    ar.SetError();
                    return;
                }
            }
        }

        void ArchiveNode(FArchive& ar, Node& node)
        {
            ar << node.Key << node.Position.X << node.Position.Z << node.Kind << node.ConstructionObject;
        }

        void ArchiveLink(FArchive& ar, Link& link)
        {
            ar << link.Key << link.From << link.To << link.TravelSeconds << link.Capacity << link.ConstructionObject;
        }

        void ArchiveCorridor(FArchive& ar, CorridorEdit& edit)
        {
            ArchiveLink(ar, edit.Edge);
            ar << edit.SampleCount;
            if (edit.SampleCount > edit.Samples.size())
            {
                ar.SetError();
                return;
            }
            for (auto& sample : std::span(edit.Samples.data(), edit.SampleCount))
                ar << sample.Position.X << sample.Position.Z << sample.Height << sample.Width;
        }

        template<sizet N>
        void ArchiveText(FArchive& ar, std::array<char, N>& text)
        {
            if (ar.IsError())
                return;
            auto length = static_cast<u32>(std::ranges::find(text, '\0') - text.begin());
            ar << length;
            if (length >= text.size())
            {
                ar.SetError();
                return;
            }
            ar.Serialize(text.data(), length);
            const std::string_view bytes(text.data(), length);
            if (bytes.find('\0') != std::string_view::npos)
                ar.SetError();
        }

        void ArchivePiste(FArchive& ar, PisteEdit& edit)
        {
            ar << edit.Key << edit.SegmentCount;
            if (edit.SegmentCount > edit.Segments.size())
            {
                ar.SetError();
                return;
            }
            for (auto& segment : std::span(edit.Segments.data(), edit.SegmentCount))
                ar << segment;
            ArchiveText(ar, edit.Name);
            ArchiveText(ar, edit.Assessed);
            ArchiveText(ar, edit.Advertised);
            ArchiveText(ar, edit.Current);
        }

        void DigestLink(CanonicalHasher& hash, const Link& link)
        {
            hash.WriteU64(link.Key);
            hash.WriteU64(link.From);
            hash.WriteU64(link.To);
            hash.WriteU32(link.TravelSeconds);
            hash.WriteU32(link.Capacity);
            hash.WriteU64(link.ConstructionObject);
        }
    } // namespace

    void Network::Serialize(FArchive& ar)
    {
        u32 version = kSaveVersion;
        ar << version;
        if (ar.IsError())
            return;
        if (version != kSaveVersion)
        {
            OLO_ERROR("[Kestrel.PisteNetwork] Save block format {} is unsupported (expected {}). Re-save using a compatible build.",
                      version, kSaveVersion);
            ar.SetError();
            return;
        }

        if (ar.IsSaving())
        {
            // Fixed wire payloads are reused here, but only the counted entries
            // and text bytes are written. No struct padding or derived index.
            WriteRecords(ar, m_Nodes, [&](Id, Node record)
                         { ArchiveNode(ar, record); });
            WriteRecords(ar, m_Corridors, [&](Id, const Corridor& corridor)
                         {
                             CorridorEdit record;
                             record.Edge = corridor.Edge;
                             record.SampleCount = static_cast<u32>(corridor.Samples.Num());
                             std::ranges::copy(corridor.Samples, record.Samples.begin());
                             ArchiveCorridor(ar, record); });
            WriteRecords(ar, m_Lifts, [&](Id, Link record)
                         { ArchiveLink(ar, record); });
            WriteRecords(ar, m_Pistes, [&](Id, const NamedPiste& piste)
                         {
                             PisteEdit record;
                             record.Key = piste.Key;
                             record.SegmentCount = static_cast<u32>(piste.Segments.Num());
                             std::ranges::copy(piste.Segments, record.Segments.begin());
                             std::ranges::copy(std::string_view(piste.Name), record.Name.begin());
                             std::ranges::copy(std::string_view(piste.Assessed), record.Assessed.begin());
                             std::ranges::copy(std::string_view(piste.Advertised), record.Advertised.begin());
                             std::ranges::copy(std::string_view(piste.Current), record.Current.begin());
                             ArchivePiste(ar, record); });
            WriteRecords(ar, m_Occupancy, [&](Id id, u32 occupancy)
                         {
                               TrafficEdit record{ id, occupancy };
                               ar << record.Segment << record.Occupancy; });
            return;
        }

        Network loaded;
        ReadRecords(ar, 25, [&]
                    {
                        Node record;
                        ArchiveNode(ar, record);
                        if (ar.IsError() || loaded.m_Nodes.contains(record.Key) || !loaded.Check(record).empty())
                            return false;
                        loaded.Apply(record);
                        return true; });
        ReadRecords(ar, 44, [&]
                    {
                        CorridorEdit record;
                        ArchiveCorridor(ar, record);
                        if (ar.IsError() || loaded.m_Graph.Segments.contains(record.Edge.Key) || !loaded.Check(record).empty())
                            return false;
                        loaded.Apply(record);
                        return true; });
        ReadRecords(ar, 40, [&]
                    {
                        Link record;
                        ArchiveLink(ar, record);
                        if (ar.IsError() || loaded.m_Graph.Segments.contains(record.Key) || !loaded.CheckLift(record).empty())
                            return false;
                        loaded.ApplyLift(record);
                        return true; });
        ReadRecords(ar, 28, [&]
                    {
                        PisteEdit record;
                        ArchivePiste(ar, record);
                        if (ar.IsError() || loaded.m_Pistes.contains(record.Key) || !loaded.Check(record).empty())
                            return false;
                        loaded.Apply(record);
                        return true; });
        ReadRecords(ar, 12, [&]
                    {
                        TrafficEdit record;
                        ar << record.Segment << record.Occupancy;
                        if (ar.IsError() || record.Occupancy == 0 || loaded.m_Occupancy.contains(record.Segment) || !loaded.Check(record).empty())
                            return false;
                        loaded.Apply(record);
                        return true; });
        if (const i64 length = ar.TotalSize(); length >= 0 && ar.Tell() != length)
            ar.SetError();
        if (ar.IsError())
        {
            OLO_ERROR("[Kestrel.PisteNetwork] The save block has invalid records or length. Load a valid save.");
            return;
        }
        *this = std::move(loaded);
    }

    void Network::Digest(CanonicalHasher& hash) const
    {
        hash.WriteU64(m_Nodes.size());
        for (const auto& [id, node] : m_Nodes)
        {
            hash.WriteU64(id);
            hash.WriteI32(node.Position.X);
            hash.WriteI32(node.Position.Z);
            hash.WriteU8(static_cast<u8>(node.Kind));
            hash.WriteU64(node.ConstructionObject);
        }

        hash.WriteU64(m_Corridors.size());
        for (const auto& [id, corridor] : m_Corridors)
        {
            DigestLink(hash, corridor.Edge);
            hash.WriteU64(static_cast<u64>(corridor.Samples.Num()));
            for (const auto& sample : corridor.Samples)
            {
                hash.WriteI32(sample.Position.X);
                hash.WriteI32(sample.Position.Z);
                hash.WriteI32(sample.Height);
                hash.WriteU32(sample.Width);
            }
        }

        hash.WriteU64(m_Lifts.size());
        for (const auto& [id, lift] : m_Lifts)
            DigestLink(hash, lift);

        hash.WriteU64(m_Pistes.size());
        for (const auto& [id, piste] : m_Pistes)
        {
            hash.WriteU64(id);
            hash.WriteU64(static_cast<u64>(piste.Segments.Num()));
            for (const Id segment : piste.Segments)
                hash.WriteU64(segment);
            hash.WriteString(std::string_view(piste.Name));
            hash.WriteString(std::string_view(piste.Assessed));
            hash.WriteString(std::string_view(piste.Advertised));
            hash.WriteString(std::string_view(piste.Current));
        }

        hash.WriteU64(m_Occupancy.size());
        for (const auto& [id, occupancy] : m_Occupancy)
        {
            hash.WriteU64(id);
            hash.WriteU32(occupancy);
        }
    }
} // namespace Kestrel::PisteNetwork
