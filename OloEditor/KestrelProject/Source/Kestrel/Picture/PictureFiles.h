#pragma once

// Where KESTREL's picture mode keeps things (issue #2183): the pictures, numbered, in a folder
// of the player's own Pictures, and the saved places in one file beside KESTREL's other user
// data. Neither is part of a resort's save. No name of a file says who made it, on which
// computer, of which resort, or when.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Camera/CameraPath.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace Kestrel::Picture
{
    // "<Pictures>/KESTREL"; empty when this computer names no such folder.
    [[nodiscard]] std::filesystem::path PicturesFolder();
    // "KESTREL-0001.png": one more than the highest number in `folder`, and never a file that is
    // there, whatever the case of its name. Does not create anything.
    [[nodiscard]] std::filesystem::path NextPictureFile(const std::filesystem::path& folder);

    // Writes a new picture to `file`, and never over one: when another KESTREL has put a picture
    // there since the name was chosen, the next free one is taken, and `file` names it. False with
    // the reason otherwise. Any thread.
    [[nodiscard]] bool WriteNewPicture(std::filesystem::path& file, u32 width, u32 height, std::span<const u8> rgb, std::string& outReason);

    // A place the player saved to come back to, on one map (the construction parcel's ID).
    struct SavedPlace
    {
        u64 Map = 0;
        OloEngine::CameraPath::Point View;
    };

    inline constexpr u32 kMaxSavedPlaces = 200;

    // One saving or deleting of a place, to be made in the file as it is by then.
    struct PlaceEdit
    {
        SavedPlace Place;
        bool Deleted = false;
    };
    // Makes the edits in `places`, in their order. A place that is gone already is no error.
    // Returns how many new ones found no room (kMaxSavedPlaces).
    u32 ApplyEdits(OloEngine::TArray<SavedPlace>& places, const OloEngine::TArray<PlaceEdit>& edits);

    // "%LOCALAPPDATA%/KESTREL/PictureMode.json"; empty when there is no such folder.
    [[nodiscard]] std::filesystem::path PlacesFile();
    // The places as the file's text, and back. Reading skips what is not a usable place and says
    // how many in `outSkipped`; false when the text is no such file at all.
    [[nodiscard]] std::string WritePlaces(const OloEngine::TArray<SavedPlace>& places);
    [[nodiscard]] bool ReadPlaces(std::string_view text, OloEngine::TArray<SavedPlace>& out, u32& outSkipped);
} // namespace Kestrel::Picture
