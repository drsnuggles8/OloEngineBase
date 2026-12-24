#pragma once

// How the sign models take a name (#2186). The art pipeline's blank markers and boards
// come with text fields (TextFields in PisteMarker.oloassetspec and ArrowBoard.oloassetspec,
// repeated here; PisteSignsTest compares them). A text is painted into the surface: the
// field is cut out of the painted face, and the piece that was cut out shows its own part
// of the trim sheet, copied texel for texel into an atlas, with the letters on it. So the
// paint, the wear and the grain run on across the seam, nothing floats above the board, and
// far away the atlas's mips fade the letters like the rest of the sheet.
//
// CPU only: what is drawn from it is PisteSigns.cpp's.

#include "Kestrel/Signs/SignLayout.h"
#include "Kestrel/Signs/SignLettering.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Vertex.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Kestrel::Signs
{
    // One text field of a model, in the model's own space, seen from its reader.
    struct Field
    {
        glm::vec3 Position{ 0.0f }; // its middle, on the painted surface
        glm::vec3 Normal{ 0.0f, 0.0f, 1.0f };
        glm::vec3 Right{ 1.0f, 0.0f, 0.0f };
        glm::vec2 Size{ 0.0f };
        glm::vec3 Ink{ 1.0f }; // sRGB
        f32 CapHeight = 0.0f;
        u32 Lines = 1;
        bool IsNumber = false;
        f32 Bow = 0.0f; // the surface falls back this far behind its middle: the domed disc

        [[nodiscard]] glm::vec3 Up() const
        {
            return glm::cross(Normal, Right);
        }
    };

    // Number and name on the front, then on the back, of a marker's disc and of a board
    // (a plain board has no number). MarkerFields has no Plain.
    [[nodiscard]] std::span<const Field> MarkerFields(Style style);
    [[nodiscard]] std::span<const Field> BoardFields(Style style);

    struct Triangles
    {
        OloEngine::TArray<OloEngine::Vertex> Vertices;
        OloEngine::TArray<u32> Indices;
    };

    // The model without the surface inside its fields, each hole a little smaller than its
    // field so that the text's surface overlaps the rim and no gap can show.
    [[nodiscard]] Triangles CutFields(std::span<const OloEngine::Vertex> vertices, std::span<const u32> indices,
                                      std::span<const Field> fields);

    // Texture coordinates as an affine map of the field: a metres to the right and b up.
    struct FieldUv
    {
        glm::vec2 Middle{ 0.0f };
        glm::vec2 PerRight{ 0.0f };
        glm::vec2 PerUp{ 0.0f };

        [[nodiscard]] glm::vec2 At(glm::vec2 offset) const
        {
            return Middle + offset.x * PerRight + offset.y * PerUp;
        }
    };
    // What a model has inside one field: its own surface, whose texture coordinates are here
    // metres from the field's middle, and where that lies on the sheet.
    struct FieldSurface
    {
        FieldUv Uv;
        Triangles Patch;
    };
    // Empty when the model has no surface there, or one whose texture is not an even map of
    // the field.
    [[nodiscard]] std::optional<FieldSurface> TakeField(std::span<const OloEngine::Vertex> vertices, std::span<const u32> indices, const Field& field);

    // ── The atlas ───────────────────────────────────────────────────────────

    // An RGBA8 picture.
    struct Picture
    {
        u32 Width = 0;
        u32 Height = 0;
        OloEngine::TArray64<u8> Texels;

        [[nodiscard]] bool IsValid() const
        {
            return Width > 0 && Height > 0 && Texels.Num() == static_cast<i64>(Width) * Height * 4;
        }
    };

    // The trim sheet the blank models are painted from. Colour is the reference size; the
    // other two may be half of it.
    struct Sheet
    {
        Picture Colour;
        Picture Normal;
        Picture Orm;

        [[nodiscard]] bool IsValid() const;
    };

    // One text on one field of one model.
    struct Request
    {
        FieldUv Uv;
        Field Where;
        std::string Text;
        u32 Group = 0; // the requests of one group follow one another and share a page
    };

    // Where a request's quad finds its texels.
    struct Tile
    {
        FieldUv Uv; // into the atlas
    };

    struct Rect
    {
        u32 X = 0;
        u32 Y = 0;
        u32 Width = 0;
        u32 Height = 0;
    };

    // Which requests one atlas holds, and where each picture goes.
    struct Page
    {
        struct Job
        {
            Rect Source; // on the sheet
            u32 X = 0;
            u32 Y = 0;
            sizet Request = 0; // the first of those that read alike
        };
        u32 Width = 0;
        u32 Height = 0;
        sizet First = 0; // its requests: First to First + Count
        sizet Count = 0;
        OloEngine::TArray<Job> Jobs;
        OloEngine::TArray<i32> JobOf; // one per request
    };

    struct Atlas
    {
        Picture Colour;
        Picture Normal; // half the colour's size, as is Orm
        Picture Orm;
        OloEngine::TArray<Tile> Tiles; // one per request of its page
    };

    // Tiles start on this grid in the sheet and in the atlas, so the first four mips of a
    // tile are the sheet's own.
    inline constexpr u32 kTileGrid = 16;
    inline constexpr u32 kTileMargin = 8;
    inline constexpr u32 kLargestAtlas = 4096;
    // A page of the largest size holds the texts of about 50 runs in 128 MiB.
    inline constexpr u32 kMostPages = 4;

    // Spreads the requests, in their order, over as few atlases as they need. Requests that
    // read alike share a picture on each page. `reason` says why some have no page: the last
    // ones when there is no room for them, all when a field lies outside the sheet.
    [[nodiscard]] std::vector<Page> PlanPages(glm::uvec2 sheet, std::span<const Request> requests, std::string& reason);
    // Paints one page of the same requests. Empty with `reason` when the sheet or a field is
    // unusable.
    [[nodiscard]] std::optional<Atlas> PaintPage(const Sheet& sheet, std::span<const Request> requests, const Page& page, std::string& reason);

    // The field's surface, showing `tile`.
    void AddPatch(Triangles& mesh, const FieldSurface& surface, const Tile& tile);
} // namespace Kestrel::Signs
