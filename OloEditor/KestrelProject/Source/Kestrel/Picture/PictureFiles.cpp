#include "OloEnginePCH.h"

#include "Kestrel/Picture/PictureFiles.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/PngWriter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <optional>

#ifdef OLO_PLATFORM_WINDOWS
#include "Platform/Windows/WindowsHWrapper.h"
#endif

namespace Kestrel::Picture
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::string_view kPicturePrefix = "KESTREL-";
        constexpr std::string_view kPictureSuffix = ".png";
        constexpr u32 kPlacesVersion = 1;
        // Far beyond any map: a number outside it is no place.
        constexpr f64 kFarthestMetres = 100'000.0;

        [[nodiscard]] bool SameLetters(const std::string_view a, const std::string_view b)
        {
            const auto lower = [](const char c)
            { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            return std::ranges::equal(a, b, {}, lower, lower);
        }

        // The number of "KESTREL-0042.png", or nothing for another name. In any case: to Windows
        // "kestrel-0042.PNG" is the same file.
        [[nodiscard]] std::optional<u32> PictureNumber(const std::string_view name)
        {
            if (name.size() <= kPicturePrefix.size() + kPictureSuffix.size() || !SameLetters(name.substr(0, kPicturePrefix.size()), kPicturePrefix) ||
                !SameLetters(name.substr(name.size() - kPictureSuffix.size()), kPictureSuffix))
                return std::nullopt;
            const std::string_view digits = name.substr(kPicturePrefix.size(), name.size() - kPicturePrefix.size() - kPictureSuffix.size());
            u32 number = 0;
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
            return error == std::errc{} && end == digits.data() + digits.size() ? std::optional(number) : std::nullopt;
        }

        [[nodiscard]] std::optional<f32> ReadNumber(const nlohmann::json& place, const char* key, const f64 low, const f64 high)
        {
            const auto found = place.find(key);
            if (found == place.end() || !found->is_number())
                return std::nullopt;
            const f64 value = found->get<f64>();
            return std::isfinite(value) && value >= low && value <= high ? std::optional(static_cast<f32>(value)) : std::nullopt;
        }

        // The same bits: a number comes back from the file as it was written.
        [[nodiscard]] bool IsSamePlace(const SavedPlace& a, const SavedPlace& b)
        {
            const auto bits = [](const SavedPlace& place)
            {
                const auto& [at, fov, focus] = place.View;
                return std::bit_cast<std::array<u32, 8>>(std::array<f32, 8>{ at.Position.x, at.Position.y, at.Position.z, at.YawDegrees,
                                                                             at.PitchDegrees, at.RollDegrees, fov, focus });
            };
            return a.Map == b.Map && bits(a) == bits(b);
        }
    } // namespace

    std::filesystem::path PicturesFolder()
    {
#ifdef OLO_PLATFORM_WINDOWS
        // Where the player's Pictures folder is, which may have been moved (to a cloud drive or
        // another disk). Windows expands the variables in it.
        std::array<wchar_t, 1024> known{};
        DWORD size = sizeof(known);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders", L"My Pictures",
                         RRF_RT_REG_SZ, nullptr, known.data(), &size) == ERROR_SUCCESS &&
            known[0] != L'\0')
            return std::filesystem::path(known.data()) / "KESTREL";
        const auto profile = Env::Get("USERPROFILE");
        return profile && !profile->empty() ? std::filesystem::path(*profile) / "Pictures" / "KESTREL" : std::filesystem::path{};
#else
        const auto home = Env::Get("HOME");
        return home && !home->empty() ? std::filesystem::path(*home) / "Pictures" / "KESTREL" : std::filesystem::path{};
#endif
    }

    std::filesystem::path NextPictureFile(const std::filesystem::path& folder)
    {
        u32 highest = 0;
        std::error_code error;
        for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error))
        {
            // The UTF-8 name: a file the player put there may have any characters.
            const std::u8string name = entry->path().filename().u8string();
            if (const auto number = PictureNumber({ reinterpret_cast<const char*>(name.data()), name.size() });
                number && *number < std::numeric_limits<u32>::max())
                highest = std::max(highest, *number);
        }
        // The picture replaces the file it is given, and a folder that could not be listed to its
        // end has a wrong highest number: a name that is taken is never handed out.
        for (u64 number = static_cast<u64>(highest) + 1;; ++number)
        {
            auto file = folder / std::format("{}{:04}{}", kPicturePrefix, number, kPictureSuffix);
            if (!std::filesystem::exists(file, error))
                return file;
        }
    }

    bool WriteNewPicture(std::filesystem::path& file, const u32 width, const u32 height, const std::span<const u8> rgb, std::string& outReason)
    {
        // Each round another KESTREL was faster, so there is an end to it.
        for (u32 round = 0; round < 20; ++round)
        {
            if (WritePng(file, width, height, rgb, outReason, PngExisting::Keep))
                return true;
            // The name was free when it was chosen: a file there now is somebody's picture.
            if (std::error_code error; !std::filesystem::exists(file, error))
                return false;
            file = NextPictureFile(file.parent_path());
        }
        return false;
    }

    std::filesystem::path PlacesFile()
    {
#ifdef OLO_PLATFORM_WINDOWS
        const auto profile = Env::Get("LOCALAPPDATA");
#else
        const auto profile = Env::Get("HOME");
#endif
        return profile && !profile->empty() ? std::filesystem::path(*profile) / "KESTREL" / "PictureMode.json" : std::filesystem::path{};
    }

    u32 ApplyEdits(TArray<SavedPlace>& places, const TArray<PlaceEdit>& edits)
    {
        u32 noRoom = 0;
        for (const PlaceEdit& edit : edits)
        {
            if (edit.Deleted)
            {
                if (const i32 found = places.IndexOfByPredicate([&edit](const SavedPlace& place)
                                                                { return IsSamePlace(place, edit.Place); });
                    found >= 0)
                    places.RemoveAt(found);
            }
            else if (places.Num() < static_cast<i32>(kMaxSavedPlaces))
                places.Add(edit.Place);
            else
                ++noRoom;
        }
        return noRoom;
    }

    std::string WritePlaces(const TArray<SavedPlace>& places)
    {
        nlohmann::json list = nlohmann::json::array();
        for (const SavedPlace& place : places)
        {
            const auto& at = place.View.At;
            // The map's ID as text: JSON readers keep only 53 bits of a number.
            list.push_back({ { "map", std::to_string(place.Map) },
                             { "x", at.Position.x },
                             { "y", at.Position.y },
                             { "z", at.Position.z },
                             { "yaw", at.YawDegrees },
                             { "pitch", at.PitchDegrees },
                             { "tilt", at.RollDegrees },
                             { "fov", place.View.FovDegrees },
                             { "focus", place.View.FocusMetres } });
        }
        return nlohmann::json{ { "schemaVersion", kPlacesVersion }, { "places", list } }.dump(2) + '\n';
    }

    bool ReadPlaces(const std::string_view text, TArray<SavedPlace>& out, u32& outSkipped)
    {
        out.Reset();
        outSkipped = 0;
        const auto document = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (!document.is_object())
            return false;
        const auto version = document.find("schemaVersion");
        const auto places = document.find("places");
        if (version == document.end() || !version->is_number_unsigned() || version->get<u64>() != kPlacesVersion || places == document.end() ||
            !places->is_array())
            return false;
        for (const auto& entry : *places)
        {
            SavedPlace place;
            bool usable = entry.is_object() && out.Num() < static_cast<i32>(kMaxSavedPlaces);
            if (usable)
            {
                const auto map = entry.find("map");
                usable = map != entry.end() && map->is_string();
                if (usable)
                {
                    const auto& digits = map->get_ref<const std::string&>();
                    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), place.Map);
                    usable = error == std::errc{} && end == digits.data() + digits.size();
                }
                const auto take = [&](f32& value, const char* key, const f64 low, const f64 high)
                {
                    const auto number = ReadNumber(entry, key, low, high);
                    usable = usable && number;
                    value = number.value_or(0.0f);
                };
                auto& at = place.View.At;
                take(at.Position.x, "x", -kFarthestMetres, kFarthestMetres);
                take(at.Position.y, "y", -kFarthestMetres, kFarthestMetres);
                take(at.Position.z, "z", -kFarthestMetres, kFarthestMetres);
                take(at.YawDegrees, "yaw", -360.0, 360.0);
                take(at.PitchDegrees, "pitch", -90.0, 90.0);
                take(at.RollDegrees, "tilt", -90.0, 90.0);
                take(place.View.FovDegrees, "fov", 1.0, 170.0);
                take(place.View.FocusMetres, "focus", 0.1, kFarthestMetres);
            }
            if (usable)
                out.Add(place);
            else
                ++outSkipped;
        }
        return true;
    }
} // namespace Kestrel::Picture
