#include "OloEnginePCH.h"

#include "OloEngine/Feedback/FeedbackPanel.h"

#include "OloEngine/ImGui/ImGuiLayer.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include <imgui.h>

namespace OloEngine
{
    namespace
    {
        template<typename T>
        bool Ready(const std::future<T>& task)
        {
            return task.valid() && task.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }
    } // namespace

    FeedbackPanel::Attachment::Attachment(FeedbackSource source)
        : Source(std::move(source))
    {
    }

    FeedbackPanel::FeedbackPanel(FeedbackClient client, TArray<FeedbackCategory> categories, TArray<FeedbackSource> sources)
        : m_Client(std::move(client)), m_Categories(std::move(categories))
    {
        for (auto& source : sources)
            m_Attachments.Add(Ref<Attachment>::Create(std::move(source)));
    }

    void FeedbackPanel::Open()
    {
        m_Open = true;
        m_Focus = true;
        if (!m_InputCapture)
            m_InputCapture.emplace();
        if (!m_Count.valid() && !m_Operation.valid())
            m_Count = std::async(std::launch::async, [client = m_Client]
                                 { return client.Count(); });
    }

    void FeedbackPanel::Poll()
    {
        if (Ready(m_Count))
            m_Pending = m_Count.get();
        if (Ready(m_Operation))
        {
            const auto result = m_Operation.get();
            m_Status = result.Message;
            m_Pending = result.Pending;
            if (m_IsSubmitting && (result.Code == FeedbackResultCode::Delivered || result.Code == FeedbackResultCode::Queued))
                ClearDraft();
            m_IsSubmitting = false;
        }
        if (!Ready(m_Preview))
            return;

        auto& attachment = *m_Attachments[m_PreviewIndex];
        auto preview = m_Preview.get();
        if (attachment.Source.HideWhilePreparing)
            m_Focus = true;
        if (m_PreviewRevoked)
            return;
        if (!preview.Rgba.IsEmpty())
        {
            const TextureSpecification spec{ .Width = preview.Width, .Height = preview.Height, .GenerateMips = false };
            attachment.Image = Texture2D::Create(spec);
            if (attachment.Image)
                attachment.Image->SetData(preview.Rgba.GetData(), static_cast<u32>(preview.Rgba.Num()));
            preview.Rgba.Empty();
        }
        attachment.Preview = std::move(preview);
    }

    void FeedbackPanel::Draw(std::string_view build, std::string_view content)
    {
        Poll();
        if (!m_Open)
            return;
        if (m_PreviewDelayFrames > 0)
        {
            if (--m_PreviewDelayFrames == 0)
                PreparePreview(m_Attachments[m_PreviewIndex]->Source);
            return;
        }
        if (m_Preview.valid() && m_Attachments[m_PreviewIndex]->Source.HideWhilePreparing)
            return;
        if (std::exchange(m_Focus, false))
            ImGui::SetNextWindowFocus();
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, { 0.5f, 0.5f });
        ImGui::SetNextWindowSize({ std::min(640.0f, viewport->WorkSize.x), std::min(700.0f, viewport->WorkSize.y) }, ImGuiCond_Appearing);
        if (ImGui::Begin("Playtest feedback", &m_Open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
        {
            const f32 footerRows = m_ConfirmDelete ? 7.0f : (m_Pending > 0 ? 5.0f : 3.0f);
            const f32 footerHeight = ImGui::GetFrameHeightWithSpacing() * footerRows;
            if (ImGui::BeginChild("Feedback fields", { 0.0f, -footerHeight }))
                DrawFields(build, content);
            ImGui::EndChild();
            ImGui::Separator();

            ImGui::BeginDisabled(m_Operation.valid() || m_Preview.valid() || m_Count.valid() || m_Categories.IsEmpty() ||
                                 m_Text[0] == '\0' || build.empty() || content.empty());
            if (ImGui::Button("Send feedback"))
                Submit(build, content);
            ImGui::EndDisabled();
            DrawQueue();
        }
        ImGui::End();
        if (!m_Open)
            m_InputCapture.reset();
    }

    void FeedbackPanel::DrawFields(std::string_view build, std::string_view content)
    {
        ImGui::TextWrapped("Tell the private playtest team what you tried, expected and experienced.");
        const auto shownBuild = build.empty() ? std::string_view("loading") : build;
        ImGui::Text("Build %.*s", static_cast<int>(shownBuild.size()), shownBuild.data());
        if (content.empty())
            ImGui::TextUnformatted("Content fingerprint loading");
        else
            ImGui::TextWrapped("Content %.*s", static_cast<int>(content.size()), content.data());

        ImGui::BeginDisabled(m_IsSubmitting || m_Categories.IsEmpty());
        if (!m_Categories.IsEmpty() && ImGui::BeginCombo("Category", m_Categories[m_Category].Label.GetData()))
        {
            for (i32 index = 0; index < m_Categories.Num(); ++index)
            {
                if (ImGui::Selectable(m_Categories[index].Label.GetData(), m_Category == index))
                    m_Category = index;
            }
            ImGui::EndCombo();
        }
        ImGui::TextUnformatted("Your experience");
        ImGui::InputTextMultiline("##experience", m_Text.data(), m_Text.size(), { -1.0f, 90.0f });
        ImGui::SeparatorText("Optional attachments");
        ImGui::TextWrapped("Review each item before choosing to include it.");
        if (ImGui::Checkbox("Allow included technical diagnostics", &m_Diagnostics) && !m_Diagnostics)
        {
            if (m_Preview.valid() && m_Attachments[m_PreviewIndex]->Source.Diagnostic)
                m_PreviewRevoked = true;
            for (auto& item : m_Attachments)
            {
                auto& attachment = *item;
                if (!attachment.Source.Diagnostic)
                    continue;
                attachment.Consented = false;
                attachment.Preview = {};
                attachment.Image.Reset();
            }
        }
        for (i32 index = 0; index < m_Attachments.Num(); ++index)
            DrawAttachment(index, *m_Attachments[index]);
        ImGui::EndDisabled();

        ImGui::TextWrapped("If delivery fails, the report and selected attachments stay in your private local queue.");
    }

    void FeedbackPanel::PreparePreview(const FeedbackSource& source)
    {
        m_PreviewRevoked = false;
        m_Preview = std::async(std::launch::async, [prepare = source.Prepare]
                               {
                try
                {
                    return prepare();
                }
                catch (const std::exception&)
                {
                    FeedbackPreview unavailable;
                    unavailable.Summary = "This attachment could not be prepared.";
                    return unavailable;
                } });
    }

    void FeedbackPanel::DrawAttachment(i32 index, Attachment& attachment)
    {
        ImGui::PushID(index);
        ImGui::BeginDisabled(attachment.Source.Diagnostic && !m_Diagnostics);
        if (ImGui::TreeNode(attachment.Source.Label.GetData()))
        {
            ImGui::BeginDisabled(m_Preview.valid());
            if (ImGui::Button("Prepare preview"))
            {
                attachment.Consented = false;
                attachment.Preview = {};
                attachment.Image.Reset();
                m_PreviewIndex = index;
                if (attachment.Source.HideWhilePreparing)
                    m_PreviewDelayFrames = 2; // Let a frame without the reporter reach the window.
                else
                    PreparePreview(attachment.Source);
            }
            ImGui::EndDisabled();
            if (m_Preview.valid() && index == m_PreviewIndex)
                ImGui::TextUnformatted("Preparing preview...");
            if (!attachment.Preview.Summary.IsEmpty())
                ImGui::TextWrapped("%s", attachment.Preview.Summary.GetData());
            if (!attachment.Preview.Text.IsEmpty() && ImGui::BeginChild("Preview", { 0.0f, 125.0f }, ImGuiChildFlags_Borders))
                ImGui::TextUnformatted(attachment.Preview.Text.GetData());
            if (!attachment.Preview.Text.IsEmpty())
                ImGui::EndChild();
            const u64 texture = attachment.Image ? ImGuiLayer::GetTextureID(*attachment.Image) : 0;
            if (texture != 0)
            {
                const auto width = static_cast<f32>(attachment.Preview.Width);
                const auto height = static_cast<f32>(attachment.Preview.Height);
                const f32 scale = std::min(ImGui::GetContentRegionAvail().x / width, 240.0f / height);
                ImGui::Image(static_cast<ImTextureID>(texture), { width * scale, height * scale });
            }
            if (attachment.Preview.Bytes && (attachment.Preview.Width == 0 || texture != 0))
                ImGui::Checkbox("Include this attachment", &attachment.Consented);
            ImGui::TreePop();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void FeedbackPanel::DrawQueue()
    {
        if (m_Operation.valid())
        {
            ImGui::TextUnformatted("Working...");
            return;
        }
        if (m_Count.valid())
        {
            ImGui::TextUnformatted("Checking the local queue...");
            return;
        }
        if (!m_Status.IsEmpty())
            ImGui::TextWrapped("%s", m_Status.GetData());
        if (m_Pending < 0)
            ImGui::TextUnformatted("The local queue could not be read.");
        if (m_Pending <= 0)
            return;

        ImGui::Text("Queued reports: %d", m_Pending);
        if (ImGui::Button("Retry a queued report"))
        {
            m_ConfirmDelete = false;
            m_Operation = std::async(std::launch::async, [client = m_Client]
                                     { return client.Retry(); });
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete a queued report"))
            m_ConfirmDelete = true;
        if (!m_ConfirmDelete)
            return;
        ImGui::TextUnformatted("Delete the same queued report that Retry would send?");
        if (ImGui::Button("Confirm deletion"))
        {
            m_ConfirmDelete = false;
            m_Operation = std::async(std::launch::async, [client = m_Client]
                                     { return client.Discard(); });
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel deletion"))
            m_ConfirmDelete = false;
    }

    void FeedbackPanel::Submit(std::string_view build, std::string_view content)
    {
        FeedbackReport report{
            .Category = m_Categories[m_Category].Id,
            .Text = FString(m_Text.data()),
            .Build = FString(build),
            .Content = FString(content),
            .Attachments = {},
            .DiagnosticsConsented = m_Diagnostics,
        };
        for (const auto& attachment : m_Attachments)
            report.Attachments.Add({ attachment->Source.Kind, attachment->Preview.Bytes, attachment->Consented, attachment->Source.Diagnostic });
        m_IsSubmitting = true;
        m_ConfirmDelete = false;
        m_Operation = std::async(std::launch::async, [client = m_Client, report = std::move(report)]
                                 { return client.Submit(report); });
    }

    void FeedbackPanel::ClearDraft()
    {
        m_Text.fill('\0');
        m_Category = 0;
        m_Diagnostics = false;
        for (auto& attachment : m_Attachments)
        {
            attachment->Consented = false;
            attachment->Preview = {};
            attachment->Image.Reset();
        }
    }
} // namespace OloEngine
