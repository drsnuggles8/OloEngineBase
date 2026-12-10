#pragma once

// The read half of the game module's authoritative-state contract (issue #1731,
// amendment of 2026-11-28). The write half is GameCommands.h.
//
// A state view is a named table the module PUBLISHES from its authoritative state:
// a row count and one tightly packed array per column. C# and UI read views; they
// never reach the state behind them, so nothing they do can change it.
//
// The shape is columns, not objects, on purpose. KESTREL's slice simulates at
// least 20 000 skiers (AUD-21), so a reader pays one native call per COLUMN per
// frame and then walks a contiguous array: no call per entity, no managed object
// per row. A single value is a view with one row.
//
// Lifetime: a column's memory belongs to the store and stays valid until the next
// publish of that view, or until the scene's world is replaced (a save-game restore
// clears the store, Clear()), whichever comes first. Publishing happens inside the module's own scheduler
// systems; readers run on the game thread between them (C# script update, UI), so
// a reader uses a column within the frame it fetched it and fetches again next
// frame. GetVersion() says whether anything was published since.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"

#include <glm/glm.hpp>

#include <atomic>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    enum class GameViewColumnType : u8
    {
        F32,
        I32,
        U32,
        U64,
        Vec2,
        Vec3,
        Vec4,
        // Appended, not inserted: the values are mirrored by the type codes in
        // OloEngine-ScriptCore's GameState.cs.
        I64,
    };

    [[nodiscard]] constexpr u32 GameViewColumnStride(GameViewColumnType type)
    {
        switch (type)
        {
            case GameViewColumnType::F32:
            case GameViewColumnType::I32:
            case GameViewColumnType::U32:
                return 4;
            case GameViewColumnType::U64:
            case GameViewColumnType::I64:
            case GameViewColumnType::Vec2:
                return 8;
            case GameViewColumnType::Vec3:
                return 12;
            case GameViewColumnType::Vec4:
                return 16;
        }
        return 0;
    }

    // Maps a C++ element type to its column type. Only the listed types are columns.
    template<typename T>
    struct GameViewColumnTypeOf;
    template<>
    struct GameViewColumnTypeOf<f32>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::F32;
    };
    template<>
    struct GameViewColumnTypeOf<i32>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::I32;
    };
    template<>
    struct GameViewColumnTypeOf<u32>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::U32;
    };
    template<>
    struct GameViewColumnTypeOf<u64>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::U64;
    };
    template<>
    struct GameViewColumnTypeOf<i64>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::I64;
    };
    template<>
    struct GameViewColumnTypeOf<glm::vec2>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::Vec2;
    };
    template<>
    struct GameViewColumnTypeOf<glm::vec3>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::Vec3;
    };
    template<>
    struct GameViewColumnTypeOf<glm::vec4>
    {
        static constexpr GameViewColumnType Value = GameViewColumnType::Vec4;
    };

    // The declared shape of one view: registered once by the module, checked on
    // every publish and every read.
    struct GameStateViewColumnDecl
    {
        std::string Name;
        GameViewColumnType Type = GameViewColumnType::F32;
    };

    struct GameStateViewDecl
    {
        std::string Name;
        std::vector<GameStateViewColumnDecl> Columns;
    };

    // One column as a reader sees it.
    struct GameStateViewColumn
    {
        const void* Data = nullptr;
        u32 RowCount = 0;
        u32 Stride = 0;
        GameViewColumnType Type = GameViewColumnType::F32;
    };

    // The per-scene store of published views. A runtime scene owns one
    // (Scene::GetGameState).
    class GameStateViewStore
    {
      private:
        struct ViewData;

      public:
        // Writes one publish of a view. Take a span per column and fill every row;
        // the publish becomes visible (and the version advances) when the writer
        // is destroyed. A column the module does not take is published zeroed.
        class Writer
        {
          public:
            Writer(const Writer&) = delete;
            Writer& operator=(const Writer&) = delete;
            Writer(Writer&& other) noexcept;
            Writer& operator=(Writer&&) = delete;
            ~Writer();

            // False when the view is not declared by the active module: the publish
            // was refused (logged once per view) and every Column() span is empty.
            [[nodiscard]] bool IsValid() const
            {
                return m_View != nullptr;
            }

            // Empty when the writer is invalid, or when the view declares no column
            // of that name and type (logged once per column).
            template<typename T>
            [[nodiscard]] std::span<T> Column(std::string_view name)
            {
                void* data = ColumnData(name, GameViewColumnTypeOf<T>::Value);
                return data ? std::span<T>(static_cast<T*>(data), m_RowCount) : std::span<T>();
            }

          private:
            friend class GameStateViewStore;
            Writer(ViewData* view, u32 rowCount)
                : m_View(view), m_RowCount(rowCount)
            {
            }
            void* ColumnData(std::string_view name, GameViewColumnType type);

            ViewData* m_View = nullptr;
            u32 m_RowCount = 0;
        };

        GameStateViewStore();
        ~GameStateViewStore();
        GameStateViewStore(const GameStateViewStore&) = delete;
        GameStateViewStore& operator=(const GameStateViewStore&) = delete;

        // Module side. `view` must be declared by the active module
        // (GameModuleRegistry::AddStateView).
        [[nodiscard]] Writer BeginPublish(std::string_view view, u32 rowCount);

        // Reader side. False when the view or column does not exist or was never
        // published; `out` is then left empty.
        [[nodiscard]] bool TryGetColumn(std::string_view view, std::string_view column, GameStateViewColumn& out) const;

        // Empty when TryGetColumn fails or the column holds another type.
        template<typename T>
        [[nodiscard]] std::span<const T> GetColumn(std::string_view view, std::string_view column) const
        {
            GameStateViewColumn found;
            if (!TryGetColumn(view, column, found) || found.Type != GameViewColumnTypeOf<T>::Value)
                return {};
            return std::span<const T>(static_cast<const T*>(found.Data), found.RowCount);
        }

        // 0 until the view's first publish since the store was created or cleared,
        // then +1 per publish. It never returns to a value it had before a Clear():
        // the count continues, so a reader that caches the version sees a restore
        // even when the restored world publishes the same number of times.
        [[nodiscard]] u64 GetVersion(std::string_view view) const;
        [[nodiscard]] u32 GetRowCount(std::string_view view) const;

        // Drops every published view (the scene's world was replaced by a
        // save-game restore). Game thread, with no Writer open.
        void Clear();

      private:
        [[nodiscard]] const ViewData* FindView(std::string_view view) const;

        // Keyed by view name. Heap nodes, so a Writer's pointer survives a rehash.
        // Locked: two Parallelizable module systems may publish (and so insert)
        // different views at the same time.
        mutable std::mutex m_ViewsMutex;
        std::unordered_map<std::string, ViewData*> m_Views;
        // The last version of every view a Clear() dropped.
        std::unordered_map<std::string, u64> m_RetiredVersions;
    };
} // namespace OloEngine
