#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Templates/UnrealTypeTraits.h"

#include <filesystem>
#include <string_view>

namespace OloEngine
{
    struct FeedbackBytes : RefCounted
    {
        TArray<u8> Data;
    };

    struct FeedbackAttachment
    {
        FString Kind;
        // Providers fill a fresh buffer, then share it read-only with the draft and sender.
        Ref<FeedbackBytes> Bytes;
        bool ReviewedAndConsented = false;
        bool Diagnostic = false;
    };

    template<>
    struct TIsTriviallyRelocatable<FeedbackAttachment>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(FeedbackAttachment::Kind)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackAttachment::Bytes)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackAttachment::ReviewedAndConsented)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackAttachment::Diagnostic)>;
    };

    struct FeedbackReport
    {
        FString Category;
        FString Text;
        FString Build;
        FString Content;
        TArray<FeedbackAttachment> Attachments;
        bool DiagnosticsConsented = false;
    };

    struct FeedbackEndpoint
    {
        FString Origin;
        // Optional trust root for the IPv4 loopback fixture.
        std::filesystem::path FixtureCA;
    };

    enum class FeedbackResultCode : u8
    {
        Empty,
        Delivered,
        Queued,
        StorageFailed,
        InvalidReport,
        Removed,
    };

    struct FeedbackResult
    {
        FeedbackResultCode Code = FeedbackResultCode::Empty;
        FString Message;
        i32 Pending = 0;
    };

    // Blocking disk/TLS operations. The game calls these only from a worker.
    // A report is durable before the first POST and retains its ID until acknowledged.
    class FeedbackClient
    {
      public:
        static constexpr i32 MaxTextBytes = 4096;
        static constexpr i32 MaxAttachmentBytes = 16 * 1024 * 1024;
        static constexpr i32 MaxWireBytes = 24 * 1024 * 1024;
        static constexpr i32 MaxPending = 16;

        FeedbackClient(std::filesystem::path directory, FeedbackEndpoint endpoint);

        [[nodiscard]] FeedbackResult Submit(const FeedbackReport& report) const;
        [[nodiscard]] FeedbackResult Retry() const;
        [[nodiscard]] FeedbackResult Discard() const;
        [[nodiscard]] i32 Count() const;

      private:
        struct PendingQueue
        {
            std::filesystem::path Next;
            i32 Count = 0;
        };

        [[nodiscard]] PendingQueue InspectQueue() const;
        [[nodiscard]] FeedbackResult Deliver(const std::filesystem::path& file, std::string_view body) const;

        std::filesystem::path m_Directory;
        FeedbackEndpoint m_Endpoint;
    };
} // namespace OloEngine
