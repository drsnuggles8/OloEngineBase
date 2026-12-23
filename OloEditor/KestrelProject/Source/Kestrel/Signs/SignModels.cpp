#include "OloEnginePCH.h"

#include "Kestrel/Signs/SignModels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Signs
{
    using namespace OloEngine;

    namespace
    {
        constexpr glm::vec3 kIvory{ 0.88f, 0.86f, 0.79f };
        constexpr glm::vec3 kDark{ 0.085f, 0.080f, 0.075f };
        constexpr std::array<glm::vec3, kRunStyleCount> kPaint{ { { 0.045f, 0.155f, 0.40f }, { 0.56f, 0.060f, 0.045f }, { 0.050f, 0.050f, 0.052f } } };

        // A board is 0.1875 m high, its capitals 40 % of that.
        constexpr f32 kBoardCaps = 0.075f;
        constexpr f32 kBoardNumberCaps = 0.071f;
        // The number is read from afar and the name from near by.
        constexpr f32 kDiscCaps = 0.088f;
        constexpr f32 kDiscNameCaps = 0.036f;

        // The hole stays this far inside the field.
        constexpr f32 kOverlap = 0.002f;
        // A vertex this near a field's plane lies on it.
        constexpr f32 kPlane = 0.0008f;
        // How far a surface's texture may be off an even map of its field.
        constexpr f32 kUvError = 0.001f;

        constexpr Field Facing(bool front, glm::vec2 middle, f32 depth, glm::vec2 size, glm::vec3 ink, f32 caps, u32 lines, bool number, f32 bow = 0.0f)
        {
            const f32 side = front ? 1.0f : -1.0f;
            return { { middle.x, middle.y, side * depth }, { 0.0f, 0.0f, side }, { side, 0.0f, 0.0f }, size, ink, caps, lines, number, bow };
        }

        // Inside the ivory ring, between the two screws.
        constexpr std::array<Field, 4> Disc()
        {
            constexpr glm::vec2 number{ 0.0f, 1.945f };
            constexpr glm::vec2 numberSize{ 0.19f, 0.105f };
            constexpr glm::vec2 name{ 0.0f, 1.837f };
            constexpr glm::vec2 nameSize{ 0.22f, 0.07f };
            constexpr f32 depth = 0.0404f;
            constexpr f32 bow = 0.01f;
            return { Facing(true, number, depth, numberSize, kIvory, kDiscCaps, 1, true, bow), Facing(true, name, depth, nameSize, kIvory, kDiscNameCaps, 2, false, bow),
                     Facing(false, number, depth, numberSize, kIvory, kDiscCaps, 1, true, bow), Facing(false, name, depth, nameSize, kIvory, kDiscNameCaps, 2, false, bow) };
        }

        constexpr std::array<Field, 4> RunBoard(glm::vec3 paint)
        {
            constexpr glm::vec2 number{ 0.185f, 0.0938f };
            constexpr glm::vec2 numberSize{ 0.088f, 0.088f };
            constexpr glm::vec2 name{ 0.5725f, 0.0938f };
            constexpr glm::vec2 nameSize{ 0.605f, 0.105f };
            constexpr f32 depth = 0.014f;
            return { Facing(true, number, depth, numberSize, paint, kBoardNumberCaps, 1, true), Facing(true, name, depth, nameSize, kIvory, kBoardCaps, 2, false),
                     Facing(false, number, depth, numberSize, paint, kBoardNumberCaps, 1, true), Facing(false, name, depth, nameSize, kIvory, kBoardCaps, 2, false) };
        }

        constexpr std::array<Field, 2> PlainBoard()
        {
            constexpr glm::vec2 name{ 0.48f, 0.0938f };
            constexpr glm::vec2 nameSize{ 0.79f, 0.105f };
            return { Facing(true, name, 0.014f, nameSize, kDark, kBoardCaps, 2, false), Facing(false, name, 0.014f, nameSize, kDark, kBoardCaps, 2, false) };
        }

        constexpr auto kDiscFields = Disc();
        constexpr std::array<std::array<Field, 4>, kRunStyleCount> kRunBoardFields{ RunBoard(kPaint[0]), RunBoard(kPaint[1]), RunBoard(kPaint[2]) };
        constexpr auto kPlainBoardFields = PlainBoard();

        // A field's own coordinates: metres right, up and out of the surface.
        glm::vec3 ToField(const Field& field, glm::vec3 p)
        {
            const glm::vec3 d = p - field.Position;
            return { glm::dot(d, field.Right), glm::dot(d, field.Up()), glm::dot(d, field.Normal) };
        }

        bool LiesOn(const Field& field, const std::array<Vertex, 3>& triangle)
        {
            const glm::vec3 normal = glm::cross(triangle[1].Position - triangle[0].Position, triangle[2].Position - triangle[0].Position);
            if (!(glm::length(normal) > 1e-12f) || glm::dot(normal, field.Normal) < 0.9f * glm::length(normal))
                return false;
            return std::ranges::all_of(triangle, [&](const Vertex& vertex)
                                       {
                const f32 out = ToField(field, vertex.Position).z;
                return out < kPlane && out > -kPlane - field.Bow; });
        }

        std::array<Vertex, 3> Corners(std::span<const Vertex> vertices, std::span<const u32> indices, sizet first)
        {
            return { vertices[indices[first]], vertices[indices[first + 1]], vertices[indices[first + 2]] };
        }

        Vertex Mix(const Vertex& a, const Vertex& b, f32 t)
        {
            Vertex out;
            out.Position = glm::mix(a.Position, b.Position, t);
            const glm::vec3 normal = glm::mix(a.Normal, b.Normal, t);
            out.Normal = glm::length(normal) > 1e-6f ? glm::normalize(normal) : a.Normal;
            out.TexCoord = glm::mix(a.TexCoord, b.TexCoord, t);
            return out;
        }

        using Polygon = std::vector<Vertex>;

        // Splits a convex polygon where `distance` changes sign: {not above zero, above zero}.
        template<typename Distance>
        std::pair<Polygon, Polygon> Split(const Polygon& polygon, const Distance& distance)
        {
            std::pair<Polygon, Polygon> parts;
            for (sizet i = 0; i < polygon.size(); ++i)
            {
                const Vertex& a = polygon[i];
                const Vertex& b = polygon[(i + 1) % polygon.size()];
                const f32 da = distance(a);
                const f32 db = distance(b);
                (da > 0.0f ? parts.second : parts.first).push_back(a);
                if ((da > 0.0f) != (db > 0.0f))
                {
                    // The same point for the triangle on the edge's other side, whichever way
                    // round it has the edge.
                    const bool ordered = std::tie(a.Position.x, a.Position.y, a.Position.z) < std::tie(b.Position.x, b.Position.y, b.Position.z);
                    const Vertex cut = ordered ? Mix(a, b, da / (da - db)) : Mix(b, a, db / (db - da));
                    parts.first.push_back(cut);
                    parts.second.push_back(cut);
                }
            }
            return parts;
        }

        // The part of a convex polygon inside a rectangle of `half` the size around the field's
        // middle; what lies beyond each side goes to `beyond`.
        Polygon Inside(Polygon polygon, const Field& field, glm::vec2 half, std::vector<Polygon>* beyond)
        {
            for (i32 side = 0; side < 4 && polygon.size() >= 3; ++side)
            {
                const i32 axis = side / 2;
                const f32 sign = side % 2 == 0 ? 1.0f : -1.0f;
                auto [within, rest] = Split(polygon, [&](const Vertex& vertex)
                                            { return sign * ToField(field, vertex.Position)[axis] - half[axis]; });
                if (beyond && rest.size() >= 3)
                    beyond->push_back(std::move(rest));
                polygon = std::move(within);
            }
            return polygon;
        }

        void AddPolygon(Triangles& mesh, const Polygon& polygon)
        {
            if (polygon.size() < 3)
                return;
            const auto first = static_cast<u32>(mesh.Vertices.Num());
            for (const Vertex& vertex : polygon)
                mesh.Vertices.Add(vertex);
            for (u32 i = 2; i < polygon.size(); ++i)
            {
                mesh.Indices.Add(first);
                mesh.Indices.Add(first + i - 1);
                mesh.Indices.Add(first + i);
            }
        }
    } // namespace

    std::span<const Field> MarkerFields(Style)
    {
        return kDiscFields;
    }

    std::span<const Field> BoardFields(Style style)
    {
        const auto index = static_cast<sizet>(style);
        if (index < kRunBoardFields.size())
            return kRunBoardFields[index];
        return kPlainBoardFields;
    }

    Triangles CutFields(std::span<const Vertex> vertices, std::span<const u32> indices, std::span<const Field> fields)
    {
        Triangles out;
        out.Vertices.Append(vertices.data(), static_cast<i32>(vertices.size()));
        for (sizet i = 0; i + 2 < indices.size(); i += 3)
        {
            const auto triangle = Corners(vertices, indices, i);
            std::vector<Polygon> kept{ Polygon(triangle.begin(), triangle.end()) };
            bool cut = false;
            for (const Field& field : fields)
            {
                if (!LiesOn(field, triangle))
                    continue;
                const glm::vec2 half = 0.5f * field.Size - kOverlap;
                std::vector<Polygon> next;
                for (Polygon& polygon : kept)
                {
                    std::vector<Polygon> pieces;
                    if (Inside(polygon, field, half, &pieces).size() < 3)
                    {
                        next.push_back(std::move(polygon)); // untouched
                        continue;
                    }
                    cut = true;
                    for (Polygon& piece : pieces)
                        next.push_back(std::move(piece));
                }
                kept = std::move(next);
            }
            if (!cut)
            {
                for (sizet corner = 0; corner < 3; ++corner)
                    out.Indices.Add(indices[i + corner]);
                continue;
            }
            for (const Polygon& polygon : kept)
                AddPolygon(out, polygon);
        }
        return out;
    }

    namespace
    {
        // From the triangle under the field's middle.
        std::optional<FieldUv> MapField(std::span<const Vertex> vertices, std::span<const u32> indices, const Field& field)
        {
            for (sizet i = 0; i + 2 < indices.size(); i += 3)
            {
                const auto triangle = Corners(vertices, indices, i);
                if (!LiesOn(field, triangle))
                    continue;
                const glm::vec2 a(ToField(field, triangle[0].Position));
                const glm::vec2 ab = glm::vec2(ToField(field, triangle[1].Position)) - a;
                const glm::vec2 ac = glm::vec2(ToField(field, triangle[2].Position)) - a;
                const f32 area = ab.x * ac.y - ab.y * ac.x;
                if (!(std::abs(area) > 1e-9f))
                    continue;
                const auto weights = [&](glm::vec2 p)
                {
                    const glm::vec2 d = p - a;
                    return glm::vec2(d.x * ac.y - d.y * ac.x, ab.x * d.y - ab.y * d.x) / area;
                };
                const auto uvAt = [&](glm::vec2 p)
                {
                    const glm::vec2 w = weights(p);
                    return triangle[0].TexCoord + w.x * (triangle[1].TexCoord - triangle[0].TexCoord) + w.y * (triangle[2].TexCoord - triangle[0].TexCoord);
                };
                const glm::vec2 w = weights(glm::vec2(0.0f));
                if (w.x < -1e-3f || w.y < -1e-3f || w.x + w.y > 1.001f)
                    continue; // not under the middle
                FieldUv uv;
                uv.Middle = uvAt({ 0.0f, 0.0f });
                uv.PerRight = uvAt({ 1.0f, 0.0f }) - uv.Middle;
                uv.PerUp = uvAt({ 0.0f, 1.0f }) - uv.Middle;
                return uv;
            }
            return {};
        }
    } // namespace

    std::optional<FieldSurface> TakeField(std::span<const Vertex> vertices, std::span<const u32> indices, const Field& field)
    {
        const auto uv = MapField(vertices, indices, field);
        if (!uv)
            return {};
        FieldSurface out{ *uv, {} };
        for (sizet i = 0; i + 2 < indices.size(); i += 3)
        {
            const auto triangle = Corners(vertices, indices, i);
            if (!LiesOn(field, triangle))
                continue;
            Polygon inside = Inside(Polygon(triangle.begin(), triangle.end()), field, 0.5f * field.Size, nullptr);
            for (Vertex& vertex : inside)
            {
                const glm::vec2 offset(ToField(field, vertex.Position));
                if (glm::length(vertex.TexCoord - uv->At(offset)) > kUvError)
                    return {};
                vertex.TexCoord = offset;
            }
            AddPolygon(out.Patch, inside);
        }
        return out;
    }

    // ── The atlas ───────────────────────────────────────────────────────────

    namespace
    {
        bool Halves(const Picture& map, const Picture& colour)
        {
            return map.IsValid() && ((map.Width == colour.Width && map.Height == colour.Height) ||
                                     (map.Width * 2 == colour.Width && map.Height * 2 == colour.Height));
        }

        Picture Blank(u32 width, u32 height)
        {
            Picture picture;
            picture.Width = width;
            picture.Height = height;
            picture.Texels.SetNumZeroed(static_cast<i64>(width) * height * 4);
            return picture;
        }

        void Copy(const Picture& from, const Rect& rect, Picture& to, u32 x, u32 y)
        {
            for (u32 row = 0; row < rect.Height; ++row)
            {
                const u8* source = from.Texels.GetData() + (static_cast<i64>(rect.Y + row) * from.Width + rect.X) * 4;
                u8* target = to.Texels.GetData() + (static_cast<i64>(y + row) * to.Width + x) * 4;
                std::memcpy(target, source, static_cast<sizet>(rect.Width) * 4);
            }
        }

        // A map's tile at half the colour's size, from a map of the full or of half the size.
        // `rect` and the target are in the colour's texels.
        void CopyHalf(const Picture& from, u32 colourWidth, const Rect& rect, Picture& to, u32 x, u32 y)
        {
            const Rect half{ rect.X / 2, rect.Y / 2, rect.Width / 2, rect.Height / 2 };
            if (from.Width != colourWidth)
            {
                Copy(from, half, to, x / 2, y / 2);
                return;
            }
            for (u32 row = 0; row < half.Height; ++row)
            {
                for (u32 column = 0; column < half.Width; ++column)
                {
                    const i64 source = (static_cast<i64>(rect.Y + 2 * row) * from.Width + rect.X + 2 * column) * 4;
                    const i64 target = (static_cast<i64>(y / 2 + row) * to.Width + x / 2 + column) * 4;
                    for (i64 channel = 0; channel < 4; ++channel)
                    {
                        const u32 sum = from.Texels[source + channel] + from.Texels[source + 4 + channel] +
                                        from.Texels[source + static_cast<i64>(from.Width) * 4 + channel] +
                                        from.Texels[source + static_cast<i64>(from.Width) * 4 + 4 + channel];
                        to.Texels[target + channel] = static_cast<u8>((sum + 2) / 4);
                    }
                }
            }
        }

        // Smooth noise between 0 and 1, the same in every run.
        f32 Noise(f32 x, f32 y)
        {
            const auto lattice = [](i32 ix, i32 iy)
            {
                u32 h = static_cast<u32>(ix) * 0x8DA6B343u ^ static_cast<u32>(iy) * 0xD8163841u;
                h = (h ^ (h >> 13)) * 0x5BD1E995u;
                return static_cast<f32>((h ^ (h >> 15)) & 0xFFFFu) / 65535.0f;
            };
            const f32 fx = std::floor(x);
            const f32 fy = std::floor(y);
            const auto ix = static_cast<i32>(fx);
            const auto iy = static_cast<i32>(fy);
            const f32 tx = glm::smoothstep(0.0f, 1.0f, x - fx);
            const f32 ty = glm::smoothstep(0.0f, 1.0f, y - fy);
            return glm::mix(glm::mix(lattice(ix, iy), lattice(ix + 1, iy), tx), glm::mix(lattice(ix, iy + 1), lattice(ix + 1, iy + 1), tx), ty);
        }

        // The sign painter's ink as years outdoors leave it: uneven, with grey runs down from
        // the top, like `paint` and `weather` in kestrel_slope_sheets.py. `right` and `up` are
        // metres on the field, `seed` sets one text's wear apart from the next one's.
        glm::vec3 Worn(glm::vec3 ink, f32 right, f32 up, f32 seed)
        {
            constexpr f32 texelsPerMetre = 930.0f;
            const f32 x = right * texelsPerMetre + seed;
            const f32 y = up * texelsPerMetre + seed * 0.37f;
            const f32 tone = 0.93f + 0.12f * Noise(x / 14.0f, y / 14.0f);
            const f32 run = glm::clamp((Noise(x / 11.0f, y / 160.0f) - 0.55f) * 3.2f, 0.0f, 1.0f);
            const f32 grime = glm::clamp((Noise(x / 5.0f, y / 5.0f) - 0.62f) * 2.0f, 0.0f, 1.0f);
            const f32 dark = 0.16f * run + 0.12f * grime;
            return glm::clamp(ink * tone * (1.0f - dark) + glm::vec3(0.20f, 0.17f, 0.13f) * (0.35f * dark), glm::vec3(0.0f), glm::vec3(1.0f));
        }

        // Shelves from the tallest tile down; false when `width` x `height` is too small.
        bool Pack(std::span<Page::Job* const> jobs, u32 width, u32 height)
        {
            u32 x = 0;
            u32 y = 0;
            u32 shelf = 0;
            for (Page::Job* job : jobs)
            {
                if (job->Source.Width > width)
                    return false;
                if (x + job->Source.Width > width)
                {
                    x = 0;
                    y += shelf;
                    shelf = 0;
                }
                if (y + job->Source.Height > height)
                    return false;
                job->X = x;
                job->Y = y;
                x += job->Source.Width;
                shelf = std::max(shelf, job->Source.Height);
            }
            return true;
        }

        // The page of these requests; empty when they do not fit the largest atlas, or, with
        // `reason`, when a field lies outside the sheet.
        std::optional<Page> PlanPage(glm::vec2 size, std::span<const Request> requests, sizet first, sizet count, std::string& reason)
        {
            Page page;
            page.First = first;
            page.Count = count;
            // What makes two tiles the same picture: the piece of the sheet, the way the field
            // lies on it, its ink and the text.
            using Key = std::tuple<u32, u32, u32, u32, i64, i64, i64, i64, u32, std::string>;
            std::map<Key, i32> known;
            for (sizet i = first; i < first + count; ++i)
            {
                const Request& request = requests[i];
                const glm::vec2 half = 0.5f * request.Where.Size;
                glm::vec2 low(std::numeric_limits<f32>::max());
                glm::vec2 high(std::numeric_limits<f32>::lowest());
                for (const glm::vec2 corner : { glm::vec2(-half.x, -half.y), glm::vec2(half.x, -half.y), glm::vec2(-half.x, half.y), half })
                {
                    const glm::vec2 texel = request.Uv.At(corner) * size;
                    low = glm::min(low, texel);
                    high = glm::max(high, texel);
                }
                low = glm::floor((low - static_cast<f32>(kTileMargin)) / static_cast<f32>(kTileGrid)) * static_cast<f32>(kTileGrid);
                high = glm::ceil((high + static_cast<f32>(kTileMargin)) / static_cast<f32>(kTileGrid)) * static_cast<f32>(kTileGrid);
                if (!(low.x >= 0.0f && low.y >= 0.0f && high.x <= size.x && high.y <= size.y))
                {
                    reason = std::format("a text field lies outside the trim sheet ({}, {} to {}, {})", low.x, low.y, high.x, high.y);
                    return {};
                }
                Page::Job job;
                job.Source = { static_cast<u32>(low.x), static_cast<u32>(low.y), static_cast<u32>(high.x - low.x), static_cast<u32>(high.y - low.y) };
                job.Request = i;
                const auto round = [](f32 value)
                { return static_cast<i64>(std::llround(static_cast<f64>(value) * 1.0e4)); };
                const glm::vec3 ink = glm::round(request.Where.Ink * 255.0f);
                const auto colour = static_cast<u32>(ink.r) << 16 | static_cast<u32>(ink.g) << 8 | static_cast<u32>(ink.b);
                Key key{ job.Source.X, job.Source.Y, job.Source.Width, job.Source.Height, round(request.Uv.PerRight.x), round(request.Uv.PerRight.y),
                         round(request.Uv.PerUp.x), round(request.Uv.PerUp.y), colour, request.Text };
                const auto [it, fresh] = known.emplace(std::move(key), page.Jobs.Num());
                page.JobOf.Add(it->second);
                if (fresh)
                    page.Jobs.Add(job);
            }

            std::vector<Page::Job*> tallest;
            for (Page::Job& job : page.Jobs)
                tallest.push_back(&job);
            std::ranges::stable_sort(tallest, std::greater<>{}, [](const Page::Job* job)
                                     { return std::pair(job->Source.Height, job->Source.Width); });
            page.Width = 1024;
            page.Height = 256;
            while (!Pack(tallest, page.Width, page.Height))
            {
                if (page.Width >= kLargestAtlas && page.Height >= kLargestAtlas)
                    return {};
                (page.Height < page.Width ? page.Height : page.Width) *= 2;
            }
            return page;
        }
    } // namespace

    bool Sheet::IsValid() const
    {
        return Colour.IsValid() && Colour.Width % kTileGrid == 0 && Colour.Height % kTileGrid == 0 && Halves(Normal, Colour) && Halves(Orm, Colour);
    }

    std::vector<Page> PlanPages(glm::uvec2 sheet, std::span<const Request> requests, std::string& reason)
    {
        reason.clear();
        // Where each group begins, and the end.
        std::vector<sizet> starts;
        for (sizet i = 0; i < requests.size(); ++i)
        {
            if (i == 0 || requests[i].Group != requests[i - 1].Group)
                starts.push_back(i);
        }
        const sizet groups = starts.size();
        starts.push_back(requests.size());

        std::vector<Page> pages;
        sizet done = 0;
        while (done < groups && pages.size() < kMostPages)
        {
            // The most groups that fit: all that are left, else by halving.
            std::optional<Page> page;
            sizet fits = 0;
            sizet tooMany = groups - done + 1;
            for (sizet attempt = groups - done; fits + 1 < tooMany; attempt = fits + (tooMany - fits) / 2)
            {
                auto plan = PlanPage(glm::vec2(sheet), requests, starts[done], starts[done + attempt] - starts[done], reason);
                if (!reason.empty())
                    return {};
                if (plan)
                {
                    page = std::move(plan);
                    fits = attempt;
                }
                else
                    tooMany = attempt;
            }
            if (!page)
                break;
            pages.push_back(std::move(*page));
            done += fits;
        }
        if (done < groups)
            reason = std::format("{} of {} signs' texts need more than {} pages of {} x {} texels", groups - done, groups, kMostPages, kLargestAtlas, kLargestAtlas);
        return pages;
    }

    std::optional<Atlas> PaintPage(const Sheet& sheet, std::span<const Request> requests, const Page& page, std::string& reason)
    {
        if (!sheet.IsValid())
        {
            reason = "the trim sheet's colour, normal and roughness maps do not match in size";
            return {};
        }
        const glm::vec2 size(static_cast<f32>(sheet.Colour.Width), static_cast<f32>(sheet.Colour.Height));
        const u32 width = page.Width;
        const u32 height = page.Height;
        Atlas atlas;
        atlas.Colour = Blank(width, height);
        atlas.Normal = Blank(width / 2, height / 2);
        atlas.Orm = Blank(width / 2, height / 2);
        const glm::vec2 atlasSize(static_cast<f32>(width), static_cast<f32>(height));
        TArray<u8> mask;
        for (i32 number = 0; number < page.Jobs.Num(); ++number)
        {
            const Page::Job& job = page.Jobs[number];
            const Request& request = requests[job.Request];
            Copy(sheet.Colour, job.Source, atlas.Colour, job.X, job.Y);
            CopyHalf(sheet.Normal, sheet.Colour.Width, job.Source, atlas.Normal, job.X, job.Y);
            CopyHalf(sheet.Orm, sheet.Colour.Width, job.Source, atlas.Orm, job.X, job.Y);

            const auto lettering = LayOutText(request.Text, request.Where.Size, request.Where.CapHeight, request.Where.Lines);
            if (lettering.Strokes.IsEmpty())
                continue;
            // Field metres of a texel of the tile: the inverse of the field's own map.
            const glm::vec2 right = request.Uv.PerRight * size;
            const glm::vec2 up = request.Uv.PerUp * size;
            const f32 determinant = right.x * up.y - right.y * up.x;
            if (!(std::abs(determinant) > 1e-6f))
            {
                reason = "a text field has no extent on the trim sheet";
                return {};
            }
            MaskPlacement placement;
            placement.StepX = glm::vec2(up.y, -right.y) / determinant;
            placement.StepY = glm::vec2(-up.x, right.x) / determinant;
            const glm::vec2 origin = glm::vec2(static_cast<f32>(job.Source.X), static_cast<f32>(job.Source.Y)) - request.Uv.Middle * size;
            placement.Origin = origin.x * placement.StepX + origin.y * placement.StepY;
            mask.Init(0, static_cast<i32>(job.Source.Width * job.Source.Height));
            PaintMask(lettering, placement, job.Source.Width, job.Source.Height, { mask.GetData(), static_cast<sizet>(mask.Num()) });
            const f32 seed = static_cast<f32>(number) * 611.0f;
            for (u32 y = 0; y < job.Source.Height; ++y)
            {
                for (u32 x = 0; x < job.Source.Width; ++x)
                {
                    const u8 cover = mask[static_cast<i32>(y * job.Source.Width + x)];
                    if (cover == 0)
                        continue;
                    const glm::vec2 at = placement.Origin + (static_cast<f32>(x) + 0.5f) * placement.StepX + (static_cast<f32>(y) + 0.5f) * placement.StepY;
                    const glm::vec3 ink = Worn(request.Where.Ink, at.x, at.y, seed) * 255.0f;
                    const f32 share = static_cast<f32>(cover) / 255.0f;
                    u8* texel = atlas.Colour.Texels.GetData() + (static_cast<i64>(job.Y + y) * width + job.X + x) * 4;
                    for (i32 channel = 0; channel < 3; ++channel)
                        texel[channel] = static_cast<u8>(std::lround(glm::mix(static_cast<f32>(texel[channel]), ink[channel], share)));
                    // Sign paint is a little smoother than the board (green is roughness).
                    if (x % 2 == 0 && y % 2 == 0)
                    {
                        u8& roughness = atlas.Orm.Texels[(static_cast<i64>((job.Y + y) / 2) * (width / 2) + (job.X + x) / 2) * 4 + 1];
                        roughness = static_cast<u8>(std::lround(static_cast<f32>(roughness) * (1.0f - 0.25f * share)));
                    }
                }
            }
        }

        atlas.Tiles.Reserve(page.JobOf.Num());
        for (i32 i = 0; i < page.JobOf.Num(); ++i)
        {
            const Page::Job& job = page.Jobs[page.JobOf[i]];
            const FieldUv& uv = requests[page.First + static_cast<sizet>(i)].Uv;
            const glm::vec2 shift = glm::vec2(static_cast<f32>(job.X), static_cast<f32>(job.Y)) - glm::vec2(static_cast<f32>(job.Source.X), static_cast<f32>(job.Source.Y));
            atlas.Tiles.Add({ { (uv.Middle * size + shift) / atlasSize, uv.PerRight * size / atlasSize, uv.PerUp * size / atlasSize } });
        }
        return atlas;
    }

    void AddPatch(Triangles& mesh, const FieldSurface& surface, const Tile& tile)
    {
        const auto first = static_cast<u32>(mesh.Vertices.Num());
        for (const Vertex& vertex : surface.Patch.Vertices)
            mesh.Vertices.Add({ vertex.Position, vertex.Normal, tile.Uv.At(vertex.TexCoord) });
        for (const u32 index : surface.Patch.Indices)
            mesh.Indices.Add(first + index);
    }
} // namespace Kestrel::Signs
