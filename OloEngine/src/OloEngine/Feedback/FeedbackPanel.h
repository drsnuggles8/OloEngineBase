#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"
#include "OloEngine/Feedback/FeedbackClient.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Templates/Function.h"
#include "OloEngine/Templates/UnrealTypeTraits.h"

#include <array>
#include <future>
#include <optional>
#include <string_view>

namespace OloEngine
{
    struct FeedbackPreview
    {
        Ref<FeedbackBytes> Bytes;
        FString Summary;
        FString Text;
        TArray<u8> Rgba;
        u32 Width = 0;
        u32 Height = 0;
    };

    struct FeedbackSource
    {
        FString Kind;
        FString Label;
        bool Diagnostic = false;
        // Runs on a worker. Capture values or immutable state, never touch a live Scene.
        TFunction<FeedbackPreview()> Prepare;
        bool HideWhilePreparing = false;
    };

    template<>
    struct TIsTriviallyRelocatable<FeedbackSource>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(FeedbackSource::Kind)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackSource::Label)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackSource::Diagnostic)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackSource::Prepare)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackSource::HideWhilePreparing)>;
    };

    struct FeedbackCategory
    {
        FString Id;
        FString Label;
    };

    template<>
    struct TIsTriviallyRelocatable<FeedbackCategory>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(FeedbackCategory::Id)> &&
            TIsTriviallyRelocatable_V<decltype(FeedbackCategory::Label)>;
    };

    class FeedbackPanel
    {
      public:
        FeedbackPanel(FeedbackClient client, TArray<FeedbackCategory> categories, TArray<FeedbackSource> sources);

        void Open();
        [[nodiscard]] bool IsOpen() const
        {
            return m_Open;
        }
        void Draw(std::string_view build, std::string_view content);

      private:
        struct Attachment : RefCounted
        {
            explicit Attachment(FeedbackSource source);

            FeedbackSource Source;
            FeedbackPreview Preview;
            Ref<Texture2D> Image;
            bool Consented = false;
        };

        void Poll();
        void DrawFields(std::string_view build, std::string_view content);
        void DrawAttachment(i32 index, Attachment& attachment);
        void PreparePreview(const FeedbackSource& source);
        void DrawQueue();
        void Submit(std::string_view build, std::string_view content);
        void ClearDraft();

        FeedbackClient m_Client;
        TArray<FeedbackCategory> m_Categories;
        TArray<Ref<Attachment>> m_Attachments;
        std::array<char, FeedbackClient::MaxTextBytes + 1> m_Text{};
        std::future<FeedbackResult> m_Operation;
        std::future<FeedbackPreview> m_Preview;
        std::future<i32> m_Count;
        std::optional<ScopedGameplayInputCapture> m_InputCapture;
        FString m_Status;
        i32 m_Category = 0;
        i32 m_PreviewIndex = 0;
        i32 m_PreviewDelayFrames = 0;
        i32 m_Pending = 0;
        bool m_IsSubmitting = false;
        bool m_Open = false;
        bool m_Focus = false;
        bool m_Diagnostics = false;
        bool m_PreviewRevoked = false;
        bool m_ConfirmDelete = false;
    };
} // namespace OloEngine
