#include "OloEnginePCH.h"

#include "PlaytestFeedback.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image_write.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        constexpr i32 kMiB = 1024 * 1024;
        constexpr i32 kLogTailBytes = 24 * 1024;
        constexpr i32 kSaveLimit = 12 * kMiB;
        constexpr i32 kTraceLimit = 12 * kMiB;
        constexpr i32 kPerformanceLimit = 64 * 1024;
        constexpr i32 kPreviewTextLimit = 8 * 1024;

        FeedbackPreview Unavailable(FString message)
        {
            FeedbackPreview preview;
            preview.Summary = std::move(message);
            return preview;
        }

        std::optional<std::filesystem::path> Newest(const std::filesystem::path& directory, std::string_view suffix)
        {
            if (directory.empty() || !std::filesystem::is_directory(directory))
                return {};
            std::optional<std::filesystem::path> best;
            std::filesystem::file_time_type latest{};
            for (const auto& entry : std::filesystem::directory_iterator(directory))
            {
                if (!std::filesystem::is_regular_file(entry.symlink_status()) || entry.path().extension() != suffix)
                    continue;
                const auto time = entry.last_write_time();
                if (!best || time > latest || (time == latest && entry.path() > *best))
                {
                    best = entry.path();
                    latest = time;
                }
            }
            return best;
        }

        Ref<FeedbackBytes> Read(const std::filesystem::path& path, i32 limit, bool tail = false)
        {
            if (path.empty() || !std::filesystem::is_regular_file(std::filesystem::symlink_status(path)))
                return {};
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            const std::streamoff length = input.tellg();
            if (length <= 0 || (!tail && length > limit))
                return {};
            const auto count = static_cast<i32>(std::min<std::streamoff>(length, limit));
            const auto skip = length - static_cast<std::streamoff>(count);
            input.seekg(skip);
            // Start the preview on a complete line, which also avoids splitting a UTF-8 character.
            if (skip > 0)
            {
                input.ignore(count, '\n');
                if (input.gcount() == count)
                    return {};
            }
            auto bytes = Ref<FeedbackBytes>::Create();
            const auto size = count - static_cast<i32>(input.gcount());
            bytes->Data.SetNumUninitialized(size);
            if (!input.read(reinterpret_cast<char*>(bytes->Data.GetData()), size))
                return {};
            return bytes;
        }

        std::string_view Text(const TArray<u8>& bytes)
        {
            return { reinterpret_cast<const char*>(bytes.GetData()), static_cast<sizet>(bytes.Num()) };
        }

        FString FileSummary(const std::filesystem::path& file, i32 bytes)
        {
            const auto name = file.filename().u8string();
            const auto utf8 = std::string_view(reinterpret_cast<const char*>(name.data()), name.size());
            return FString(std::format("{} ({} bytes)", utf8, bytes));
        }

        FeedbackPreview LogPreview(const std::filesystem::path& file)
        {
            auto bytes = Read(file, kLogTailBytes, true);
            if (!bytes)
                return Unavailable("The current game log could not be read.");
            FeedbackPreview preview;
            preview.Summary = "Recent game log. Review it for names, paths and other private details.";
            preview.Text = FString(Text(bytes->Data));
            preview.Bytes = std::move(bytes);
            return preview;
        }

        FeedbackPreview SavePreview(const std::filesystem::path& directory)
        {
            const auto file = Newest(directory, SaveGameManager::kSaveFileExtension);
            if (!file)
                return Unavailable("No local save found. Press F5 in the game to make a quick save.");
            const auto observedTime = std::filesystem::last_write_time(*file);
            auto bytes = Read(*file, kSaveLimit);
            if (!bytes)
                return Unavailable("The latest save could not be read or exceeds 12 MiB.");
            SaveGameHeader header;
            SaveGameMetadata metadata;
            if (!SaveGameFile::ReadMetadata(*file, header, metadata) || std::filesystem::last_write_time(*file) != observedTime)
                return Unavailable("The latest save changed or its metadata could not be read. Prepare the preview again.");
            FeedbackPreview preview;
            preview.Summary = FileSummary(*file, bytes->Data.Num());
            preview.Text = FString(std::format("Shares the complete local save, including resort state and player-entered names.\n"
                                               "Display name: {}\nScene: {}\nSaved entities: {}\nSave format: {}\nKESTREL save version: {}",
                                               metadata.DisplayName, metadata.SceneName, metadata.EntityCount, header.FormatVersion,
                                               header.GameModuleSaveVersion));
            preview.Bytes = std::move(bytes);
            return preview;
        }

        FeedbackPreview JsonPreview(const std::filesystem::path& directory, bool trace)
        {
            const auto file = Newest(directory, ".json");
            if (!file)
                return Unavailable(trace ? "No local command trace found in KESTREL/PlaytestTraces."
                                         : "No local performance report found. Finish a benchmark or a playtest session first.");
            auto bytes = Read(*file, trace ? kTraceLimit : kPerformanceLimit);
            if (!bytes)
                return Unavailable(trace ? "The latest trace could not be read or exceeds 12 MiB."
                                         : "The latest performance report could not be read or exceeds 64 KiB.");
            const auto document = nlohmann::json::parse(Text(bytes->Data), nullptr, false);
            if (!document.is_object())
                return Unavailable("The latest diagnostic is not readable JSON.");

            FeedbackPreview preview;
            preview.Summary = FileSummary(*file, bytes->Data.Num());
            if (trace)
            {
                const auto format = document.find("format");
                const auto snapshots = document.find("checkpoints");
                const auto commands = document.find("commands");
                const auto initial = document.find("initial");
                if (format == document.end() || *format != "olo-game-trace" || snapshots == document.end() ||
                    !snapshots->is_array() || snapshots->empty() || commands == document.end() || !commands->is_array() ||
                    initial == document.end() || !initial->is_object())
                    return Unavailable("The latest trace is missing its command replay checkpoints.");
                auto commandPreview = nlohmann::json::array();
                const sizet previewCount = std::min<sizet>(commands->size(), 20);
                for (sizet index = 0; index < previewCount; ++index)
                {
                    const auto& command = (*commands)[index];
                    commandPreview.push_back({
                        { "command", command.value("command", nlohmann::json{}) },
                        { "instant", command.value("instant", nlohmann::json{}) },
                        { "applied", command.value("applied", nlohmann::json{}) },
                    });
                }
                nlohmann::json summary{
                    { "build", document.value("build", nlohmann::json{}) },
                    { "content_fingerprint", document.value("content_fingerprint", nlohmann::json{}) },
                    { "initial_state_kind", initial->value("kind", nlohmann::json{}) },
                    { "recorded_commands", commands->size() },
                    { "first_commands", std::move(commandPreview) },
                    { "checkpoints", snapshots->size() },
                    { "last_checkpoint", snapshots->back() },
                };
                const auto excerpt = summary.dump(2);
                preview.Text = FString(std::format("Shares the full trace, including any starting save and recorded commands.\n{}",
                                                   std::string_view(excerpt).substr(0, kPreviewTextLimit)));
            }
            else
            {
                const auto schema = document.find("schemaVersion");
                const auto mode = document.find("mode");
                if (schema == document.end() || !schema->is_number_integer() || mode == document.end() ||
                    !((*schema == 1 && (*mode == "session" || *mode == "benchmark")) || (*schema == 3 && *mode == "benchmark")))
                    return Unavailable("The latest performance report uses an unknown schema.");
                preview.Text = FString(Text(bytes->Data));
            }
            preview.Bytes = std::move(bytes);
            return preview;
        }

        struct WindowPixels
        {
            explicit WindowPixels(HWND window)
                : Window(window), Source(GetDC(window)), Image(Source ? CreateCompatibleDC(Source) : nullptr)
            {
            }
            ~WindowPixels()
            {
                if (Original)
                    SelectObject(Image, Original);
                if (Bitmap)
                    DeleteObject(Bitmap);
                if (Image)
                    DeleteDC(Image);
                if (Source)
                    ReleaseDC(Window, Source);
            }
            WindowPixels(const WindowPixels&) = delete;
            WindowPixels& operator=(const WindowPixels&) = delete;

            HWND Window;
            HDC Source;
            HDC Image;
            HBITMAP Bitmap = nullptr;
            HGDIOBJ Original = nullptr;
        };

        FeedbackPreview Screenshot(HWND window)
        {
            RECT area{};
            if (!window || GetForegroundWindow() != window || IsIconic(window) || !GetClientRect(window, &area) ||
                area.right <= 0 || area.bottom <= 0)
                return Unavailable("Bring the game window to the foreground and try again.");
            const auto width = static_cast<i32>(std::min(area.right, 800L));
            const auto height = static_cast<i32>(std::max(1LL, (static_cast<i64>(area.bottom) * width) / area.right));
            if (height > 800)
                return Unavailable("Resize the game to a wider window and try again.");

            WindowPixels capture(window);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* bgra = nullptr;
            if (capture.Image)
                capture.Bitmap = CreateDIBSection(capture.Image, &info, DIB_RGB_COLORS, &bgra, nullptr, 0);
            if (!capture.Bitmap || !bgra)
                return Unavailable("A screenshot could not be captured.");
            capture.Original = SelectObject(capture.Image, capture.Bitmap);
            if (!capture.Original || !StretchBlt(capture.Image, 0, 0, width, height,
                                                 capture.Source, 0, 0, area.right, area.bottom, SRCCOPY))
                return Unavailable("A screenshot could not be captured.");
            GdiFlush();

            FeedbackPreview preview;
            preview.Width = static_cast<u32>(width);
            preview.Height = static_cast<u32>(height);
            const i32 pixelBytes = width * height * 4;
            preview.Rgba.SetNumUninitialized(pixelBytes);
            const auto* source = static_cast<const u8*>(bgra);
            bool nonBlack = false;
            for (i32 i = 0; i < pixelBytes; i += 4)
            {
                preview.Rgba[i] = source[i + 2];
                preview.Rgba[i + 1] = source[i + 1];
                preview.Rgba[i + 2] = source[i];
                preview.Rgba[i + 3] = 255;
                nonBlack |= (source[i] | source[i + 1] | source[i + 2]) != 0;
            }
            if (!nonBlack)
                return Unavailable("The game window returned a blank screenshot.");
            auto png = Ref<FeedbackBytes>::Create();
            const auto append = [](void* context, void* data, int size)
            {
                static_cast<TArray<u8>*>(context)->Append(static_cast<const u8*>(data), size);
            };
            if (stbi_write_png_to_func(append, &png->Data, width, height, 4, preview.Rgba.GetData(), width * 4) == 0)
                return Unavailable("The screenshot could not be encoded.");
            preview.Summary = "Game window screenshot. Review the image for anything you want to keep private.";
            preview.Bytes = std::move(png);
            return preview;
        }
    } // namespace

    std::unique_ptr<FeedbackPanel> CreatePlaytestFeedback()
    {
        const auto profile = Env::Get("LOCALAPPDATA");
        const auto root = profile && !profile->empty() ? std::filesystem::path(*profile) / "KESTREL" : std::filesystem::path{};
        const auto origin = Env::Get("KESTREL_FEEDBACK_ORIGIN").value_or("");
        const auto fixtureCA = Env::Get("KESTREL_FEEDBACK_FIXTURE_CA").value_or("");
        const auto window = glfwGetWin32Window(static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow()));
        const auto log = std::filesystem::absolute(Log::Get().GetLogFileName());
        const auto saves = SaveGameManager::GetSaveDirectory();
        const auto traces = root.empty() ? root : root / "PlaytestTraces";
        const auto performance = root.empty() ? root : root / "PlaytestReports";
        TArray<FeedbackCategory> categories{
            { "positive", "Something good" },
            { "friction", "Something frustrating" },
            { "bug", "Something broke" },
            { "other", "Other experience" },
        };
        TArray<FeedbackSource> sources{
            { "screenshot", "Screenshot", false, [window]
              { return Screenshot(window); }, true },
            { "log", "Recent game log", true, [log]
              { return LogPreview(log); } },
            { "save", "Local save", true, [saves]
              { return SavePreview(saves); } },
            { "trace", "Command trace", true, [traces]
              { return JsonPreview(traces, true); } },
            { "performance", "Performance report", true, [performance]
              { return JsonPreview(performance, false); } },
        };
        FeedbackEndpoint endpoint{ FString(origin), fixtureCA };
        return std::make_unique<FeedbackPanel>(
            FeedbackClient(root.empty() ? root : root / "FeedbackQueue", std::move(endpoint)), std::move(categories), std::move(sources));
    }
} // namespace Kestrel
