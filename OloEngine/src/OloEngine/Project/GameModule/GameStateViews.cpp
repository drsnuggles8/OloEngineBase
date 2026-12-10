#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameStateViews.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <cstring>
#include <mutex>
#include <unordered_set>

namespace OloEngine
{
    struct GameStateViewStore::ViewData
    {
        struct ColumnData
        {
            std::string Name;
            GameViewColumnType Type = GameViewColumnType::F32;
            // u64 words, so every column type (at most 4-byte-aligned floats and
            // 8-byte u64) is correctly aligned. Keeps its allocation between
            // publishes: a steady-state publish allocates nothing.
            TArray<u64> Words;
        };

        std::string Name;
        std::vector<ColumnData> Columns;
        u32 RowCount = 0;
        // Counts every publish of this name since the store was created, across
        // Clear(): a view recreated after a restore continues from the old count.
        u64 Version = 0;
        // Published since the store was created or last cleared.
        bool Published = false;
        // Set by the publish that owns the view; atomic, so two systems publishing
        // the same view cannot both claim it.
        std::atomic<bool> Publishing = false;
    };

    namespace
    {
        // One log line per offending name, not one per tick. Locked: a module may
        // publish from a Parallelizable system.
        void LogOnce(const std::string& key, const std::string& message)
        {
            static std::mutex s_Mutex;
            static std::unordered_set<std::string> s_Reported;
            bool first = false;
            {
                std::scoped_lock lock(s_Mutex);
                first = s_Reported.insert(key).second;
            }
            if (first)
                OLO_CORE_ERROR("[GameStateViews] {}", message);
        }
    } // namespace

    GameStateViewStore::GameStateViewStore() = default;

    GameStateViewStore::~GameStateViewStore()
    {
        for (auto& [name, view] : m_Views)
            delete view;
    }

    GameStateViewStore::Writer::Writer(Writer&& other) noexcept
        : m_View(other.m_View), m_RowCount(other.m_RowCount)
    {
        other.m_View = nullptr;
    }

    GameStateViewStore::Writer::~Writer()
    {
        if (!m_View)
            return;
        m_View->RowCount = m_RowCount;
        ++m_View->Version;
        m_View->Published = true;
        // Released last, so the row count and version are written inside the claim:
        // a second publisher cannot claim the view before they are.
        m_View->Publishing.store(false, std::memory_order_release);
    }

    void* GameStateViewStore::Writer::ColumnData(std::string_view name, GameViewColumnType type)
    {
        if (!m_View)
            return nullptr;
        for (ViewData::ColumnData& column : m_View->Columns)
        {
            if (column.Name != name)
                continue;
            if (column.Type != type)
            {
                LogOnce(m_View->Name + "." + column.Name + "#type",
                        "view '" + m_View->Name + "' column '" + column.Name +
                            "' was written with a different element type than the module declared; nothing was written");
                return nullptr;
            }
            return column.Words.GetData();
        }
        LogOnce(m_View->Name + "." + std::string(name),
                "view '" + m_View->Name + "' declares no column '" + std::string(name) + "'; nothing was written");
        return nullptr;
    }

    GameStateViewStore::Writer GameStateViewStore::BeginPublish(std::string_view view, u32 rowCount)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        const GameStateViewDecl* decl = module ? module->FindStateView(view) : nullptr;
        if (!decl)
        {
            LogOnce(std::string(view),
                    "view '" + std::string(view) +
                        "' is not declared by the active game module (GameModuleRegistry::AddStateView); the publish was refused");
            return Writer(nullptr, 0);
        }

        ViewData* slot = nullptr;
        {
            std::scoped_lock lock(m_ViewsMutex);
            ViewData*& entry = m_Views[decl->Name];
            if (!entry)
            {
                entry = new ViewData();
                entry->Name = decl->Name;
                if (const auto retired = m_RetiredVersions.find(decl->Name); retired != m_RetiredVersions.end())
                    entry->Version = retired->second;
                entry->Columns.reserve(decl->Columns.size());
                for (const GameStateViewColumnDecl& columnDecl : decl->Columns)
                {
                    ViewData::ColumnData& column = entry->Columns.emplace_back();
                    column.Name = columnDecl.Name;
                    column.Type = columnDecl.Type;
                }
            }
            slot = entry;
        }
        if (slot->Publishing.exchange(true))
        {
            LogOnce(slot->Name + "#nested",
                    "view '" + slot->Name + "' was published again while a previous publish was still open; the second publish was refused");
            return Writer(nullptr, 0);
        }

        for (ViewData::ColumnData& column : slot->Columns)
        {
            const sizet bytes = static_cast<sizet>(rowCount) * GameViewColumnStride(column.Type);
            const i32 words = static_cast<i32>((bytes + sizeof(u64) - 1) / sizeof(u64));
            // Never shrinks, so a steady-state publish allocates nothing; zeroed,
            // so a column the module does not fill reads as zeros, not as the
            // previous publish.
            column.Words.SetNumUninitialized(words, EAllowShrinking::No);
            if (words > 0)
                std::memset(column.Words.GetData(), 0, static_cast<sizet>(words) * sizeof(u64));
        }
        return Writer(slot, rowCount);
    }

    const GameStateViewStore::ViewData* GameStateViewStore::FindView(std::string_view view) const
    {
        // A heterogeneous lookup would avoid this temporary, but readers fetch one
        // column per frame, not one per row.
        std::scoped_lock lock(m_ViewsMutex);
        const auto it = m_Views.find(std::string(view));
        return it != m_Views.end() ? it->second : nullptr;
    }

    bool GameStateViewStore::TryGetColumn(std::string_view view, std::string_view column, GameStateViewColumn& out) const
    {
        out = {};
        const ViewData* data = FindView(view);
        if (!data || !data->Published || data->Publishing)
            return false;
        for (const ViewData::ColumnData& candidate : data->Columns)
        {
            if (candidate.Name != column)
                continue;
            out.Data = candidate.Words.GetData();
            out.RowCount = data->RowCount;
            out.Stride = GameViewColumnStride(candidate.Type);
            out.Type = candidate.Type;
            return true;
        }
        return false;
    }

    u64 GameStateViewStore::GetVersion(std::string_view view) const
    {
        const ViewData* data = FindView(view);
        return data && data->Published ? data->Version : 0;
    }

    u32 GameStateViewStore::GetRowCount(std::string_view view) const
    {
        const ViewData* data = FindView(view);
        return data && data->Published ? data->RowCount : 0;
    }

    void GameStateViewStore::Clear()
    {
        std::scoped_lock lock(m_ViewsMutex);
        for (auto& [name, view] : m_Views)
        {
            OLO_CORE_ASSERT(!view->Publishing, "GameStateViewStore::Clear with view '{}' still being published", name);
            m_RetiredVersions[name] = view->Version;
            delete view;
        }
        m_Views.clear();
    }
} // namespace OloEngine
