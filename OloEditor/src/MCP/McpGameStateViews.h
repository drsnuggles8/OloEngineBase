#pragma once

// Shared, editor-side schema, argument parsing and result shaping for the
// read-only MCP tool `olo_game_state_views` (issue #2160): the tables the active
// game module publishes for its own HUD and C# scripts (GameStateViews.h).
//
// Without `view` the tool lists what the module declares; with it, one page of
// that view's rows. It reads the same columns the HUD reads and writes nothing:
// the store has no write path for a reader.
//
// Header-only and editor-free, so the unit test drives it against a real store
// without linking McpToolsScene.cpp.

#include "MCP/McpSchemaBuilder.h"
#include "OloEngine/Project/GameModule/GameStateViews.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::MCP::GameStateViewsTool
{
    using Json = nlohmann::json;

    inline constexpr u32 kDefaultPageSize = 50;
    inline constexpr u32 kMaxPageSize = 200;

    struct Request
    {
        std::string View;                 // empty: list the declared views
        std::vector<std::string> Columns; // empty: every column
        u32 Page = 0;
        u32 PageSize = kDefaultPageSize;
    };

    // What the handler gathers on the main thread.
    struct Facts
    {
        std::string ModuleName; // empty when no module is active
        std::span<const GameStateViewDecl> Declared;
        bool HasActiveScene = false;
        bool IsPlaying = false;
        u64 SimulationTick = 0;
        // Null when the scene has no game state yet (nothing was ever published).
        const GameStateViewStore* Store = nullptr;
    };

    [[nodiscard]] inline Json InputSchema()
    {
        return Schema::Object()
            .Prop("view", Schema::String().Desc("The view to read, e.g. 'Kestrel.Lifts'. Omit to list every view the active module declares, with its columns."))
            .Prop("columns", Schema::Array(Schema::String()).MinItems(1).Desc("Only these columns of 'view', in this order (default: all)."))
            .Pagination("Rows per page (default 50, max 200).")
            .NoAdditional();
    }

    [[nodiscard]] inline Json OutputSchema()
    {
        const auto columns = []
        {
            return Schema::Array(Schema::Object()
                                     .Prop("name", Schema::String())
                                     .Prop("type", Schema::String().Enum({ "f32", "i32", "u32", "i64", "u64", "vec2", "vec3", "vec4" })));
        };
        return Schema::Object()
            .Prop("module", Schema::String().Desc("The active game module's name."))
            .Prop("isPlaying", Schema::Bool().Desc("Whether the editor is in Play mode; a module publishes while its world runs."))
            .Prop("simulationTick", Schema::Int().Min(0).Desc("The scene's simulation tick at the read."))
            .Prop("views", Schema::Array(Schema::Object()
                                             .Prop("name", Schema::String())
                                             .Prop("columns", columns())
                                             .Prop("published", Schema::Bool().Desc("Whether the open scene has published it; false means a read of it is refused."))
                                             .Prop("rowCount", Schema::Int().Min(0).Desc("Rows in the latest publish (only when published)."))
                                             .Prop("version", Schema::Int().Min(0).Desc("Publish count (only when published).")))
                               .Desc("The declared views (only when 'view' was omitted)."))
            .Prop("view", Schema::String().Desc("The view that was read (only with 'view', like every field below)."))
            .Prop("version", Schema::Int().Min(1).Desc("The view's publish count. Pages with different versions are from different publishes."))
            .Prop("columns", columns().Desc("The columns each row carries, in order."))
            .Prop("rowCount", Schema::Int().Min(0).Desc("Rows in the view, before paging."))
            .Prop("page", Schema::Int().Min(0))
            .Prop("pageSize", Schema::Int().Min(1))
            .Prop("returned", Schema::Int().Min(0).Desc("Rows in this page."))
            .Prop("nextPage", Schema::Int().Min(1).Desc("Next zero-based page; omitted on the last page."))
            .Prop("rows", Schema::Array(Schema::Object()).Desc("One object per row, keyed by column name. i64 and u64 values are decimal strings, because a JSON number loses digits past 2^53; vectors are number arrays; a non-finite float is the string 'NaN', 'Infinity' or '-Infinity'."))
            .Required({ "module", "isPlaying", "simulationTick" });
    }

    // The schema has already been enforced by the dispatcher; this narrows the
    // values and refuses the combinations a schema cannot express.
    [[nodiscard]] inline std::optional<Request> ParseArgs(const Json& args, std::string& outError)
    {
        Request request;
        if (const auto it = args.find("view"); it != args.end() && it->is_string())
        {
            request.View = it->get<std::string>();
            if (request.View.empty())
            {
                outError = "'view' is empty. Omit it to list the views.";
                return std::nullopt;
            }
        }
        if (const auto it = args.find("columns"); it != args.end() && it->is_array())
        {
            for (const Json& column : *it)
            {
                if (!column.is_string())
                {
                    outError = "'columns' takes column names.";
                    return std::nullopt;
                }
                std::string name = column.get<std::string>();
                if (std::ranges::find(request.Columns, name) == request.Columns.end())
                    request.Columns.push_back(std::move(name));
            }
        }
        if (request.View.empty() && (args.contains("columns") || args.contains("page") || args.contains("pageSize")))
        {
            outError = "'columns', 'page' and 'pageSize' select rows of one view: give 'view' too.";
            return std::nullopt;
        }
        if (const auto it = args.find("page"); it != args.end() && it->is_number_integer())
            request.Page = static_cast<u32>(std::clamp<i64>(it->get<i64>(), 0, 100'000'000));
        if (const auto it = args.find("pageSize"); it != args.end() && it->is_number_integer())
            request.PageSize = static_cast<u32>(std::clamp<i64>(it->get<i64>(), 1, kMaxPageSize));
        return request;
    }

    [[nodiscard]] inline const char* TypeName(GameViewColumnType type)
    {
        switch (type)
        {
            case GameViewColumnType::F32:
                return "f32";
            case GameViewColumnType::I32:
                return "i32";
            case GameViewColumnType::U32:
                return "u32";
            case GameViewColumnType::U64:
                return "u64";
            case GameViewColumnType::I64:
                return "i64";
            case GameViewColumnType::Vec2:
                return "vec2";
            case GameViewColumnType::Vec3:
                return "vec3";
            case GameViewColumnType::Vec4:
                return "vec4";
        }
        return "unknown";
    }

    // The shortest decimal that is this float, as the game would print it: a plain
    // widening to double prints 0.1f as 0.10000000149011612. JSON has no NaN or
    // infinity and nlohmann would write null, so those are named.
    [[nodiscard]] inline Json FloatToJson(f32 value)
    {
        if (std::isnan(value))
            return "NaN";
        if (std::isinf(value))
            return value > 0.0f ? "Infinity" : "-Infinity";
        std::array<char, 32> text{};
        const auto written = std::to_chars(text.data(), text.data() + text.size(), value);
        f64 shortest = static_cast<f64>(value);
        std::from_chars(text.data(), written.ptr, shortest);
        return shortest;
    }

    [[nodiscard]] inline Json CellToJson(const GameStateViewColumn& column, u32 row)
    {
        const auto* cell = static_cast<const u8*>(column.Data) + static_cast<sizet>(row) * column.Stride;
        const auto read = [cell]<typename T>(T value)
        {
            std::memcpy(&value, cell, sizeof(T));
            return value;
        };
        const auto vector = [cell](u32 components)
        {
            Json out = Json::array();
            for (u32 i = 0; i < components; ++i)
            {
                f32 value = 0.0f;
                std::memcpy(&value, cell + static_cast<sizet>(i) * sizeof(f32), sizeof(f32));
                out.push_back(FloatToJson(value));
            }
            return out;
        };
        switch (column.Type)
        {
            case GameViewColumnType::F32:
                return FloatToJson(read(0.0f));
            case GameViewColumnType::I32:
                return read(i32{ 0 });
            case GameViewColumnType::U32:
                return read(u32{ 0 });
            case GameViewColumnType::U64:
                return std::to_string(read(u64{ 0 }));
            case GameViewColumnType::I64:
                return std::to_string(read(i64{ 0 }));
            case GameViewColumnType::Vec2:
                return vector(2);
            case GameViewColumnType::Vec3:
                return vector(3);
            case GameViewColumnType::Vec4:
                return vector(4);
        }
        return nullptr;
    }

    // The tool's answer, or nullopt with a sentence saying why there is none. A
    // missing module, scene, view or publish is always an error: an empty table
    // would read as "the game has no lifts".
    [[nodiscard]] inline std::optional<Json> Build(const Facts& facts, const Request& request, std::string& outError)
    {
        if (facts.ModuleName.empty())
        {
            outError = "No game module is active: the open project names none, or this editor was built without it "
                       "(OLO_GAME_PROJECT). There are no state views to read.";
            return std::nullopt;
        }
        if (!facts.HasActiveScene)
        {
            outError = "No scene is loaded, so nothing can have published a state view.";
            return std::nullopt;
        }
        if (facts.Declared.empty())
        {
            outError = "The active game module '" + facts.ModuleName + "' declares no state views.";
            return std::nullopt;
        }

        const auto versionOf = [&facts](const std::string& view) -> u64
        {
            return facts.Store ? facts.Store->GetVersion(view) : 0;
        };
        const auto columnToJson = [](const GameStateViewColumnDecl& column)
        {
            return Json{ { "name", column.Name }, { "type", TypeName(column.Type) } };
        };

        Json out{ { "module", facts.ModuleName },
                  { "isPlaying", facts.IsPlaying },
                  { "simulationTick", facts.SimulationTick } };

        if (request.View.empty())
        {
            Json views = Json::array();
            for (const GameStateViewDecl& decl : facts.Declared)
            {
                Json columns = Json::array();
                for (const GameStateViewColumnDecl& column : decl.Columns)
                    columns.push_back(columnToJson(column));
                const u64 version = versionOf(decl.Name);
                Json view{ { "name", decl.Name }, { "columns", std::move(columns) }, { "published", version != 0 } };
                if (version != 0)
                {
                    view["rowCount"] = facts.Store->GetRowCount(decl.Name);
                    view["version"] = version;
                }
                views.push_back(std::move(view));
            }
            out["views"] = std::move(views);
            return out;
        }

        const auto decl = std::ranges::find(facts.Declared, request.View, &GameStateViewDecl::Name);
        if (decl == facts.Declared.end())
        {
            outError = "The active game module '" + facts.ModuleName + "' declares no state view '" + request.View +
                       "'. It declares:";
            for (const GameStateViewDecl& candidate : facts.Declared)
                outError += " " + candidate.Name;
            return std::nullopt;
        }

        const u64 version = versionOf(decl->Name);
        if (version == 0)
        {
            outError = "'" + decl->Name + "' has not been published in the open scene. ";
            outError += facts.IsPlaying
                            ? "The game is running, so its system has not reached that publish yet, or has nothing to publish."
                            : "A module publishes while its world runs: enter Play first (olo_scene_play).";
            return std::nullopt;
        }

        std::vector<const GameStateViewColumnDecl*> selected;
        if (request.Columns.empty())
        {
            for (const GameStateViewColumnDecl& column : decl->Columns)
                selected.push_back(&column);
        }
        for (const std::string& name : request.Columns)
        {
            const auto column = std::ranges::find(decl->Columns, name, &GameStateViewColumnDecl::Name);
            if (column == decl->Columns.end())
            {
                outError = "'" + decl->Name + "' has no column '" + name + "'. Its columns:";
                for (const GameStateViewColumnDecl& candidate : decl->Columns)
                    outError += " " + candidate.Name;
                return std::nullopt;
            }
            selected.push_back(&*column);
        }

        std::vector<GameStateViewColumn> data(selected.size());
        Json columns = Json::array();
        for (sizet i = 0; i < selected.size(); ++i)
        {
            if (!facts.Store->TryGetColumn(decl->Name, selected[i]->Name, data[i]))
            {
                outError = "'" + decl->Name + "' is being published right now. Read it again.";
                return std::nullopt;
            }
            columns.push_back(columnToJson(*selected[i]));
        }

        const u32 rowCount = facts.Store->GetRowCount(decl->Name);
        const u64 begin = std::min<u64>(static_cast<u64>(request.Page) * request.PageSize, rowCount);
        const u64 end = std::min<u64>(begin + request.PageSize, rowCount);
        Json rows = Json::array();
        for (u64 row = begin; row < end; ++row)
        {
            Json cells = Json::object();
            for (sizet i = 0; i < selected.size(); ++i)
                cells[selected[i]->Name] = CellToJson(data[i], static_cast<u32>(row));
            rows.push_back(std::move(cells));
        }

        out["view"] = decl->Name;
        out["version"] = version;
        out["columns"] = std::move(columns);
        out["rowCount"] = rowCount;
        out["page"] = request.Page;
        out["pageSize"] = request.PageSize;
        out["returned"] = end - begin;
        if (end < rowCount)
            out["nextPage"] = request.Page + 1;
        out["rows"] = std::move(rows);
        return out;
    }
} // namespace OloEngine::MCP::GameStateViewsTool
