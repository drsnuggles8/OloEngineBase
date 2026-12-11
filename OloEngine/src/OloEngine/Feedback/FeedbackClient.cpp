#include "OloEnginePCH.h"

#include "OloEngine/Feedback/FeedbackClient.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/UTF8.h"

#include <array>
#include <fstream>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#ifdef _WIN32
#include <Windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace OloEngine
{
    namespace
    {
        using Json = nlohmann::json;
        const std::regex kReportId("[0-9a-f]{32}");
        const std::regex kToken("[a-z0-9][a-z0-9_-]{0,31}");
        const std::regex kOrigin("https://127[.]0[.]0[.]1(:[1-9][0-9]{0,4})?");

#ifdef _WIN32
        bool IsPrivatePrincipal(PSID principal, PSID user)
        {
            return EqualSid(principal, user) || IsWellKnownSid(principal, WinCreatorOwnerRightsSid) ||
                   IsWellKnownSid(principal, WinLocalSystemSid) || IsWellKnownSid(principal, WinBuiltinAdministratorsSid);
        }

        bool HasPrivateAcl(const std::filesystem::path& path)
        {
            HANDLE token = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
                return false;
            alignas(TOKEN_USER) std::array<unsigned char, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> storage{};
            DWORD length = 0;
            const auto gotUser = GetTokenInformation(token, TokenUser, storage.data(), static_cast<DWORD>(storage.size()), &length);
            CloseHandle(token);
            if (!gotUser)
                return false;
            const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.data());

            auto name = path.native();
            PSID owner = nullptr;
            PACL acl = nullptr;
            PSECURITY_DESCRIPTOR descriptor = nullptr;
            const auto result = GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
                                                      OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                                      &owner, nullptr, &acl, nullptr, &descriptor);
            const std::unique_ptr<void, decltype(&LocalFree)> descriptorOwner(descriptor, &LocalFree);
            if (result != ERROR_SUCCESS || !owner || !acl || !IsPrivatePrincipal(owner, user->User.Sid))
                return false;
            for (DWORD index = 0; index < acl->AceCount; ++index)
            {
                void* entry = nullptr;
                if (!GetAce(acl, index, &entry))
                    return false;
                const auto type = static_cast<const ACE_HEADER*>(entry)->AceType;
                if (type == ACCESS_DENIED_ACE_TYPE)
                    continue;
                if (type != ACCESS_ALLOWED_ACE_TYPE ||
                    !IsPrivatePrincipal(&static_cast<ACCESS_ALLOWED_ACE*>(entry)->SidStart, user->User.Sid))
                    return false;
            }
            return true;
        }

        bool EnsurePrivateQueueDirectory(const std::filesystem::path& directory)
        {
            if (!std::filesystem::exists(std::filesystem::symlink_status(directory)))
            {
                if (const auto parent = directory.parent_path(); !parent.empty())
                    std::filesystem::create_directories(parent);
                PSECURITY_DESCRIPTOR descriptor = nullptr;
                // Protected DACL with inheritable owner rights, SYSTEM and administrators.
                if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                        L"D:P(A;OICI;FA;;;OW)(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
                    return false;
                const std::unique_ptr<void, decltype(&LocalFree)> descriptorOwner(descriptor, &LocalFree);
                SECURITY_ATTRIBUTES attributes{ sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE };
                if (!CreateDirectoryW(directory.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS)
                    return false;
            }
            return std::filesystem::is_directory(std::filesystem::symlink_status(directory)) && HasPrivateAcl(directory);
        }
#else
        bool SyncQueueDirectory(const std::filesystem::path& directory)
        {
            const int handle = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (handle < 0)
                return false;
            const int result = fsync(handle);
            close(handle);
            return result == 0;
        }

        bool SyncQueueAncestors(const std::filesystem::path& directory)
        {
            auto parent = std::filesystem::canonical(directory).parent_path();
            for (;;)
            {
                if (!SyncQueueDirectory(parent))
                    return false;
                const auto next = parent.parent_path();
                if (next.empty() || next == parent)
                    return true;
                parent = next;
            }
        }
#endif

        // A second playtest process must not retry a report another process
        // is deleting, or admit a report while another submit fills the queue.
        class QueueLease
        {
          public:
            explicit QueueLease(const std::filesystem::path& directory)
            {
                if (directory.empty())
                    return;
#ifdef _WIN32
                if (!EnsurePrivateQueueDirectory(directory))
                    return;
#else
                const bool created = std::filesystem::create_directories(directory);
                constexpr auto privatePermissions = std::filesystem::perms::owner_all;
                if (created)
                    std::filesystem::permissions(directory, privatePermissions);
                if ((std::filesystem::status(directory).permissions() & ~privatePermissions) != std::filesystem::perms::none)
                    return;
                if (!std::filesystem::is_directory(std::filesystem::symlink_status(directory)))
                    return;
                // Publish the lock file only after the new directory entries can survive a power cut.
                if (!std::filesystem::exists(directory / ".lock") && !SyncQueueAncestors(directory))
                    return;
#endif
                const auto lock = directory / ".lock";
#ifdef _WIN32
                m_Handle = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
                m_Handle = open(lock.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (m_Handle >= 0 && flock(m_Handle, LOCK_EX | LOCK_NB) != 0)
                {
                    close(m_Handle);
                    m_Handle = -1;
                }
#endif
            }

            ~QueueLease()
            {
                if (Acquired())
                {
#ifdef _WIN32
                    CloseHandle(m_Handle);
#else
                    close(m_Handle);
#endif
                }
            }

            QueueLease(const QueueLease&) = delete;
            QueueLease& operator=(const QueueLease&) = delete;

            [[nodiscard]] bool Acquired() const
            {
#ifdef _WIN32
                return m_Handle != INVALID_HANDLE_VALUE;
#else
                return m_Handle >= 0;
#endif
            }

          private:
#ifdef _WIN32
            HANDLE m_Handle = INVALID_HANDLE_VALUE;
#else
            int m_Handle = -1;
#endif
        };

        std::string NewReportId()
        {
            std::array<unsigned char, 16> random{};
            if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
                throw std::runtime_error("Report ID unavailable");
            std::string id;
            id.reserve(random.size() * 2);
            constexpr std::string_view hex = "0123456789abcdef";
            for (const auto byte : random)
            {
                id.push_back(hex[byte >> 4]);
                id.push_back(hex[byte & 15]);
            }
            return id;
        }

        std::string ToBase64(const TArray<u8>& bytes)
        {
            std::string encoded(4 * ((static_cast<sizet>(bytes.Num()) + 2) / 3) + 1, '\0');
            const auto length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()), bytes.GetData(), bytes.Num());
            encoded.resize(static_cast<sizet>(length));
            return encoded;
        }

        bool HasFeedbackText(std::string_view text)
        {
            for (sizet offset = 0; offset < text.size();)
            {
                u32 scalar = 0;
                sizet advance = 0;
                UTF8::DecodeCodepoint(text, offset, scalar, advance);
                offset += advance;
                const bool space = (scalar >= 0x09 && scalar <= 0x0d) || (scalar >= 0x1c && scalar <= 0x20) ||
                                   scalar == 0x85 || scalar == 0xa0 || scalar == 0x1680 ||
                                   (scalar >= 0x2000 && scalar <= 0x200a) || scalar == 0x2028 ||
                                   scalar == 0x2029 || scalar == 0x202f || scalar == 0x205f || scalar == 0x3000;
                if (!space)
                    return text.find('\0') == std::string_view::npos;
            }
            return false;
        }

        std::string Serialize(const FeedbackReport& report, const std::string& id)
        {
            const auto text = report.Text.ToStdString();
            const auto build = report.Build.ToStdString();
            const auto content = report.Content.ToStdString();
            const auto category = report.Category.ToStdString();
            if (text.size() > FeedbackClient::MaxTextBytes || !HasFeedbackText(text) ||
                build.empty() || build.size() > 128 || content.empty() || content.size() > 128 || !std::regex_match(category, kToken))
                throw std::invalid_argument("Enter feedback and wait for the build and content identifiers.");

            auto attachments = Json::array();
            i32 size = 0;
            for (const auto& attachment : report.Attachments)
            {
                if (!attachment.ReviewedAndConsented || (attachment.Diagnostic && !report.DiagnosticsConsented))
                    continue;
                const auto kind = attachment.Kind.ToStdString();
                if (!std::regex_match(kind, kToken) || !attachment.Bytes || attachment.Bytes->Data.IsEmpty())
                    throw std::invalid_argument("Review the selected attachment again.");
                if (attachment.Bytes->Data.Num() > FeedbackClient::MaxAttachmentBytes - size)
                    throw std::invalid_argument("The selected attachments exceed 16 MiB. Remove an attachment and try again.");
                size += attachment.Bytes->Data.Num();
                attachments.push_back({ { "kind", kind }, { "consent", true }, { "data", ToBase64(attachment.Bytes->Data) } });
            }
            return Json{
                { "version", 1 }, { "id", id }, { "category", category }, { "text", text }, { "build", build }, { "content", content }, { "diagnostics", report.DiagnosticsConsented }, { "attachments", std::move(attachments) }
            }.dump();
        }

        bool Acknowledged(const std::string& wire, const std::string& id)
        {
            const auto ack = Json::parse(wire, nullptr, false);
            return ack.is_object() && ack.contains("id") && ack["id"] == id;
        }
    } // namespace

    FeedbackClient::FeedbackClient(std::filesystem::path directory, FeedbackEndpoint endpoint)
        : m_Directory(std::move(directory)), m_Endpoint(std::move(endpoint))
    {
    }

    FeedbackClient::PendingQueue FeedbackClient::InspectQueue() const
    {
        PendingQueue queue;
        if (m_Directory.empty() || !std::filesystem::exists(m_Directory))
            return queue;
        for (const auto& item : std::filesystem::directory_iterator(m_Directory))
        {
            const auto& file = item.path();
            if (std::filesystem::is_regular_file(item.symlink_status()) && file.extension() == ".json" &&
                std::regex_match(file.stem().string(), kReportId))
            {
                ++queue.Count;
                if (queue.Next.empty() || file < queue.Next)
                    queue.Next = file;
            }
        }
        return queue;
    }

    i32 FeedbackClient::Count() const
    {
        try
        {
            return InspectQueue().Count;
        }
        catch (const std::filesystem::filesystem_error&)
        {
            return -1;
        }
    }

    FeedbackResult FeedbackClient::Submit(const FeedbackReport& report) const
    {
        try
        {
            const QueueLease lease(m_Directory);
            if (!lease.Acquired())
                return { FeedbackResultCode::StorageFailed, "The private queue is busy or unavailable. Your draft is still open.", Count() };
            const i32 pending = InspectQueue().Count;
            if (pending >= MaxPending)
                return { FeedbackResultCode::StorageFailed, "The queue is full. Retry or delete a queued report first.", pending };

            const auto id = NewReportId();
            const auto body = Serialize(report, id);
            if (body.size() > MaxWireBytes)
                return { FeedbackResultCode::InvalidReport, "The report is too large. Remove an attachment and try again.", pending };
            const auto file = m_Directory / (id + ".json");
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            options.Durable = true;
            if (!FileSystem::WriteFileAtomically(file, body, options))
            {
                // A failed directory sync can leave the renamed file visible.
                std::error_code removeError;
                std::filesystem::remove(file, removeError);
                std::error_code inspectError;
                if (removeError && std::filesystem::is_regular_file(std::filesystem::symlink_status(file, inspectError)))
                    return { FeedbackResultCode::Queued, "The local report exists but its disk sync failed. Retry will reuse that queued copy.", Count() };
                return { FeedbackResultCode::StorageFailed, "The report could not be saved locally. Your draft is still open.", Count() };
            }
            auto result = Deliver(file, body);
            if (result.Code == FeedbackResultCode::InvalidReport)
            {
                std::error_code removeError;
                std::filesystem::remove(file, removeError);
                result.Message = removeError ? "The service refused the report. Your draft is still open, and the queued copy could not be removed."
                                             : "The service refused the report. Edit your draft or remove an attachment, then try again.";
                result.Pending = Count();
            }
            return result;
        }
        catch (const std::invalid_argument& error)
        {
            return { FeedbackResultCode::InvalidReport, FString(error.what()), Count() };
        }
        catch (const Json::exception&)
        {
            return { FeedbackResultCode::InvalidReport, "The report contains invalid text. Your draft is still open.", Count() };
        }
        catch (const std::exception&)
        {
            return { FeedbackResultCode::StorageFailed, "The report could not be saved locally. Your draft is still open.", Count() };
        }
    }

    FeedbackResult FeedbackClient::Retry() const
    {
        try
        {
            const QueueLease lease(m_Directory);
            if (!lease.Acquired())
                return { FeedbackResultCode::StorageFailed, "The private queue is busy or unavailable. Try again shortly.", Count() };
            const auto queue = InspectQueue();
            if (queue.Next.empty())
                return { FeedbackResultCode::Empty, "There are no queued reports.", 0 };
            const auto& file = queue.Next;
#ifdef _WIN32
            if (!HasPrivateAcl(file))
                return { FeedbackResultCode::StorageFailed, "The queued report has shared permissions. Delete it or restore its private permissions.", queue.Count };
#else
            if (!SyncQueueDirectory(m_Directory))
                return { FeedbackResultCode::Queued, "The local report is still queued. Its disk sync failed, so delivery was deferred.", queue.Count };
#endif
            const auto size = std::filesystem::file_size(file);
            if (size == 0 || size > MaxWireBytes)
                return { FeedbackResultCode::Queued, "The queued report has an invalid size. You can delete it.", queue.Count };
            std::ifstream input(file, std::ios::binary);
            std::string body(static_cast<sizet>(size), '\0');
            if (!input.read(body.data(), static_cast<std::streamsize>(body.size())) || input.peek() != std::char_traits<char>::eof())
                return { FeedbackResultCode::Queued, "The queued report could not be read. You can retry or delete it.", queue.Count };
            input.close();
            return Deliver(file, body);
        }
        catch (const std::filesystem::filesystem_error&)
        {
            return { FeedbackResultCode::StorageFailed, "The feedback queue could not be read.", Count() };
        }
    }

    FeedbackResult FeedbackClient::Discard() const
    {
        try
        {
            const QueueLease lease(m_Directory);
            if (!lease.Acquired())
                return { FeedbackResultCode::StorageFailed, "The private queue is busy or unavailable. Try again shortly.", Count() };
            const auto queue = InspectQueue();
            if (queue.Next.empty())
                return { FeedbackResultCode::Empty, "There are no queued reports.", 0 };
            if (std::filesystem::remove(queue.Next))
                return { FeedbackResultCode::Removed, "Deleted one queued report.", Count() };
        }
        catch (const std::filesystem::filesystem_error&)
        {
        }
        return { FeedbackResultCode::StorageFailed, "The queued report could not be deleted.", Count() };
    }

    FeedbackResult FeedbackClient::Deliver(const std::filesystem::path& file, std::string_view body) const
    {
        try
        {
            const auto origin = m_Endpoint.Origin.ToStdString();
            if (!std::regex_match(origin, kOrigin))
                return { FeedbackResultCode::Queued, "Saved locally. Configure the local HTTPS fixture to retry delivery.", Count() };

            httplib::Client client(origin);
            client.enable_server_certificate_verification(true);
            client.enable_server_hostname_verification(true);
            client.set_follow_location(false);
            client.set_connection_timeout(2);
            client.set_read_timeout(3);
            client.set_write_timeout(3);
            client.set_max_timeout(6500);
            client.set_payload_max_length(1024);
            client.set_decompress(false);
            if (!m_Endpoint.FixtureCA.empty())
                client.set_ca_cert_path(m_Endpoint.FixtureCA.string());

            const auto response = client.Post("/v1/reports", body.data(), body.size(), "application/json");
            if (!response)
                return { FeedbackResultCode::Queued, "Saved locally. Connection or HTTPS verification failed. Retry when the service is available.", Count() };
            if (response->status == 429)
                return { FeedbackResultCode::Queued, "Saved locally. The service is receiving too many reports. Retry in a minute.", Count() };
            if (response->status == 400 || response->status == 409 || response->status == 411 ||
                response->status == 413 || response->status == 415)
                return { FeedbackResultCode::InvalidReport, "The service refused this queued report. You can delete it.", Count() };
            if ((response->status != 200 && response->status != 201) || !Acknowledged(response->body, file.stem().string()))
                return { FeedbackResultCode::Queued, "Saved locally. The service did not accept the report. You can retry or delete it.", Count() };

            std::error_code removeError;
            std::filesystem::remove(file, removeError);
            return { FeedbackResultCode::Delivered,
                     removeError ? "Feedback received. The local copy could not be removed." : "Feedback received. Thank you!",
                     Count() };
        }
        catch (const std::exception&)
        {
            return { FeedbackResultCode::Queued, "Saved locally. Delivery could not be confirmed. You can retry.", Count() };
        }
    }
} // namespace OloEngine
