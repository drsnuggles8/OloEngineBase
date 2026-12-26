#pragma once

#include "OloEngine/Core/Base.h"

#include <filesystem>
#include <span>
#include <string>

namespace OloEngine
{
    // What WritePng does with a file that is there already.
    enum class PngExisting : u8
    {
        Replace,
        Keep // the write fails, however late the other file came
    };

    // Writes `rgb` (three bytes a pixel, rows from the top, no padding) as an 8-bit RGB PNG in the
    // sRGB colour space. For pictures of any size: the rows are compressed as they are written, so
    // no second copy of the picture is held, and stb_image_write's int sizes do not limit it.
    //
    // The file holds the picture and nothing else: no text, time or program name. It replaces
    // `file` only when it is complete. False with the reason otherwise. Any thread.
    [[nodiscard]] bool WritePng(const std::filesystem::path& file, u32 width, u32 height, std::span<const u8> rgb, std::string& outReason,
                                PngExisting existing = PngExisting::Replace);
} // namespace OloEngine
