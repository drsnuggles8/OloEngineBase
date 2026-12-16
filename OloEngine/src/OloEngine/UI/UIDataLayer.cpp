#include "OloEnginePCH.h"
#include "OloEngine/UI/UIDataLayer.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/UI/UINavigationSystem.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/jit/jit.h>
#include <mono/metadata/class.h>
#include <mono/metadata/loader.h>
#include <mono/metadata/object.h>
#include <mono/metadata/attrdefs.h>
#endif

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        struct Value
        {
            std::string Text;
            f32 Number = 0;
        };

        template<typename T>
        Value Numeric(T number)
        {
            if (!std::isfinite(number))
                return {};
            return { std::format("{}", number), static_cast<f32>(number) };
        }

        // Read storage, never invoke an arbitrary getter (a getter could
        // submit commands, mutate the world or destroy this entity). Resolve
        // both the instance and its class anew across Mono domain reloads.
        std::optional<Value> ReadProperty(Entity widget, const std::string& property)
        {
#if OLO_ENABLE_CSHARP_SCRIPTING
            if (ScriptEngine::GetSceneContext() != widget.GetScene() || !widget.GetScene()->IsEntityLiveForScripts(widget.GetUUID()))
                return {};
            auto* instance = ScriptEngine::GetManagedInstance(widget.GetUUID());
            if (!instance)
                return {};
            auto* klass = mono_object_get_class(instance);
            auto* prop = mono_class_get_property_from_name(klass, property.c_str());
            auto* getter = prop ? mono_property_get_get_method(prop) : nullptr;
            if (!getter || (mono_method_get_flags(getter, nullptr) & MONO_METHOD_ATTR_ACCESS_MASK) != MONO_METHOD_ATTR_PUBLIC)
                return {};
            auto* field = mono_class_get_field_from_name(mono_property_get_parent(prop), ("<" + property + ">k__BackingField").c_str());
            if (!field || (mono_field_get_flags(field) & MONO_FIELD_ATTR_STATIC) != 0)
                return {};
            auto read = [instance, field]<typename T>()
            {
                T result{};
                mono_field_get_value(instance, field, &result);
                return result;
            };
            switch (mono_type_get_type(mono_field_get_type(field)))
            {
                case MONO_TYPE_I4:
                    return Numeric(read.operator()<i32>());
                case MONO_TYPE_U4:
                    return Numeric(read.operator()<u32>());
                case MONO_TYPE_I8:
                    return Numeric(read.operator()<i64>());
                case MONO_TYPE_U8:
                    return Numeric(read.operator()<u64>());
                case MONO_TYPE_R4:
                    return Numeric(read.operator()<f32>());
                case MONO_TYPE_STRING:
                {
                    auto* value = read.operator()<MonoString*>();
                    if (!value)
                        return {};
                    char* text = mono_string_to_utf8(value);
                    if (!text)
                        return {};
                    Value result{ text };
                    mono_free(text);
                    return result;
                }
                default:
                    return {};
            }
#else
            (void)widget;
            (void)property;
            return {};
#endif
        }

        using Column = GameStateViewColumn;
        // Visit a packed span once per column. In particular sorting an i64
        // balance or a u64 id never narrows it to a floating-point sort key.
        template<typename F>
        bool Visit(const Column& column, F&& visit)
        {
            auto typed = [&]<typename T>()
            { visit(std::span<const T>(static_cast<const T*>(column.Data), column.RowCount)); };
            switch (column.Type)
            {
                case GameViewColumnType::I32:
                    typed.template operator()<i32>();
                    break;
                case GameViewColumnType::U32:
                    typed.template operator()<u32>();
                    break;
                case GameViewColumnType::I64:
                    typed.template operator()<i64>();
                    break;
                case GameViewColumnType::U64:
                    typed.template operator()<u64>();
                    break;
                case GameViewColumnType::F32:
                    typed.template operator()<f32>();
                    break;
                default:
                    return false;
            }
            return true;
        }

        std::optional<UIStyle> ResolveStyle(const UIDataComponent& data)
        {
            if (data.m_Theme == 0 || !Project::HasAssetManager() || !AssetManager::IsAssetHandleValid(data.m_Theme) ||
                AssetManager::GetAssetType(data.m_Theme) != AssetType::UITheme)
                return {};
            if (const auto theme = AssetManager::GetAsset<UITheme>(data.m_Theme))
            {
                if (auto it = theme->Styles().find(data.m_Style); it != theme->Styles().end())
                    return it->second;
            }
            return {};
        }

        void ParseColumns(UIDataState& state)
        {
            state.Columns.Empty();
            std::string_view names = state.Binding.m_Columns;
            if (names.empty())
                return;
            for (;;)
            {
                const auto comma = names.find(',');
                const auto name = names.substr(0, comma);
                if (name.empty() || state.Columns.Num() >= 32)
                {
                    state.Columns.Empty();
                    return;
                }
                state.Columns.Add(FString(name));
                if (comma == std::string_view::npos)
                    return;
                names.remove_prefix(comma + 1);
            }
        }

        bool Fetch(const GameStateViewStore& views, const UIDataState& state, TArray<Column>& columns)
        {
            if (state.Columns.IsEmpty() || state.Version == 0)
                return false;
            for (const auto& name : state.Columns)
            {
                Column column;
                if (!views.TryGetColumn(state.Binding.m_Source, name.ToView(), column) ||
                    column.RowCount > static_cast<u32>(std::numeric_limits<i32>::max()) ||
                    !Visit(column, [](auto) {}))
                    return false;
                columns.Add(column);
            }
            return true;
        }

        void IndexRows(const GameStateViewStore& views, UIDataState& state, const TArray<Column>& columns)
        {
            const auto& binding = state.Binding;
            const auto keys = views.GetColumn<u64>(binding.m_Source, binding.m_KeyColumn);
            if (keys.size() != columns[0].RowCount)
                return;
            std::unordered_set<u64> seen;
            seen.reserve(keys.size());
            state.Order.Reserve(static_cast<i32>(keys.size()));
            u32 index = 0;
            for (const u64 key : keys)
            {
                if (!seen.insert(key).second)
                {
                    state.Order.Empty();
                    return;
                }
                state.Order.Add(UIRecord{ key, index++ });
            }
            if (state.Selected && !seen.contains(*state.Selected))
                state.Selected.reset();
            if (binding.m_SortColumn < 0 || binding.m_SortColumn >= columns.Num() || state.Order.Num() < 2)
                return;
            Visit(columns[binding.m_SortColumn], [&](auto values)
                  { std::sort(state.Order.GetData(), state.Order.GetData() + state.Order.Num(), [&](UIRecord a, UIRecord b)
                              {
                    const auto left = values[a.Index];
                    const auto right = values[b.Index];
                    if (std::isfinite(left) != std::isfinite(right))
                        return std::isfinite(left);
                    if (left < right)
                        return !binding.m_Descending;
                    if (right < left)
                        return binding.m_Descending;
                    return a.Key < b.Key; }); });
        }

        void ProjectRows(Entity widget, UIDataState& state, bool refresh)
        {
            const auto& binding = state.Binding;
            const auto& rect = widget.GetComponent<UIResolvedRectComponent>();
            auto& scroll = widget.GetComponent<UIScrollViewComponent>();
            const auto& views = widget.GetScene()->GetGameState().Views;
            TArray<Column> columns;
            if (refresh)
            {
                state.Order.Empty();
                state.Hovered.reset();
                if (Fetch(views, state, columns))
                    IndexRows(views, state, columns);
                if (state.Order.IsEmpty())
                    state.Selected.reset();
            }

            const auto height = static_cast<f32>(std::clamp(binding.m_RowHeight, 8, 512));
            scroll.m_ContentSize.y = height * static_cast<f32>(state.Order.Num()) + state.Header();
            const auto window = ComputeUIRowWindow(static_cast<u32>(state.Order.Num()), height,
                                                   rect.m_Size.y / rect.m_Scale - state.Header(), scroll.m_ScrollPosition.y);
            scroll.m_ScrollPosition.y = window.Scroll;
            const bool refill = refresh || state.Window.First != window.First || state.Window.Count != window.Count;
            state.Window = window;
            if (!refill)
                return;
            const i32 width = state.Columns.Num();
            if (window.Count > 65536 || (window.Count && !refresh && !Fetch(views, state, columns)))
            {
                state.Window = {};
                return;
            }
            const auto count = static_cast<i32>(window.Count);
            state.Rows.SetNum(count, EAllowShrinking::No);
            state.Cells.SetNum(count * width, EAllowShrinking::No);
            if (!count)
                return;
            for (i32 slot = 0; slot < count; ++slot)
                state.Rows[slot] = state.Order[static_cast<i32>(window.First) + slot];
            for (i32 col = 0; col < width; ++col)
            {
                Visit(columns[col], [&](auto values)
                      {
                    for (i32 slot = 0; slot < count; ++slot)
                    {
                        const auto row = state.Rows[slot];
                        auto value = Numeric(values[row.Index]);
                        if (!binding.m_FormatKey.empty())
                            value.Text = LocalizationManager::Format(binding.m_FormatKey, {{"value",value.Text},{"key",std::to_string(row.Key)}});
                        state.Cells[slot * width + col] = FString(value.Text);
                    } });
            }
        }

        void ProjectValue(Entity widget, UIDataState& state, Value value)
        {
            const auto& binding = state.Binding;
            state.Chart.Empty();
            if (!binding.m_Source.empty())
            {
                TArray<Column> columns;
                if (Fetch(widget.GetScene()->GetGameState().Views, state, columns))
                {
                    Visit(columns[0], [&](auto values)
                          {
                        if (values.empty())
                            return;
                        value = Numeric(values.front());
                        if (binding.m_ChartType == 1 || binding.m_ChartType == 2)
                        {
                            TArray<f64> samples;
                            samples.Reserve(static_cast<i32>(values.size()));
                            for (auto v : values)
                                samples.Add(static_cast<f64>(v));
                            BuildUIChart({ samples.GetData(), values.size() }, binding.m_ChartType == 2, state.Chart);
                        } });
                }
            }
            if (widget.HasComponent<UITextComponent>())
            {
                auto& text = widget.GetComponent<UITextComponent>().m_Text;
                text = binding.m_FormatKey.empty() || value.Text.empty() ? value.Text : LocalizationManager::Format(binding.m_FormatKey, { { "value", value.Text } });
            }
            if (widget.HasComponent<UIProgressBarComponent>())
                widget.GetComponent<UIProgressBarComponent>().m_Value = value.Number;
        }
    } // namespace

    f32 UIDataState::Header() const
    {
        return Columns.Num() > 1 ? static_cast<f32>(std::clamp(Binding.m_RowHeight, 8, 512)) : 0.0f;
    }

    const UIDataState* UIDataLayer::Find(entt::entity id) const
    {
        const auto it = m_States.find(id);
        return it == m_States.end() ? nullptr : &it->second;
    }

    u32 UIDataLayer::Update(Scene& scene)
    {
        u32 updates = 0;
        for (auto& [id, state] : m_States)
            state.Seen = false;
        const u64 locale = LocalizationManager::GetGeneration();
        for (auto&& [id, data, rect] : scene.GetAllEntitiesWith<UIDataComponent, UIResolvedRectComponent>().each())
        {
            Entity widget{ id, &scene };
            if (!(rect.m_Scale > 0) || !std::isfinite(rect.m_Scale))
                continue;
            auto [it, fresh] = m_States.try_emplace(id);
            auto& state = it->second;
            state.Seen = true;
            state.Min = rect.m_Position;
            state.Max = state.Min + rect.m_Size;
            state.Clipped = false;
            for (auto parent = widget.GetParent(); parent && !parent.HasComponent<UICanvasComponent>(); parent = parent.GetParent())
            {
                if (parent.HasComponent<UIScrollViewComponent>() && parent.HasComponent<UIResolvedRectComponent>())
                {
                    const auto& bounds = parent.GetComponent<UIResolvedRectComponent>();
                    state.Min = glm::max(state.Min, bounds.m_Position);
                    state.Max = glm::min(state.Max, bounds.m_Position + bounds.m_Size);
                    state.Clipped = true;
                }
            }
            const bool list = widget.HasComponent<UIScrollViewComponent>() && !data.m_Source.empty();
            const bool changed = fresh || state.Binding != data || state.ScrollView != list;
            if (changed)
            {
                if (state.Binding.m_Source != data.m_Source || state.Binding.m_KeyColumn != data.m_KeyColumn || list != state.ScrollView)
                {
                    state.Selected.reset();
                    state.Hovered.reset();
                    state.Order.Empty();
                    state.Window = {};
                }
                state.Binding = data;
                state.ScrollView = list;
                ParseColumns(state);
            }
            state.Style = ResolveStyle(data);
            const auto version = data.m_Source.empty() ? 0 : scene.GetGameState().Views.GetVersion(data.m_Source);
            bool refresh = changed || version != state.Version || locale != state.Locale;
            state.Version = version;
            state.Locale = locale;
            std::optional<Value> managed;
            if (data.m_Source.empty() && !data.m_Property.empty())
            {
                managed = ReadProperty(widget, data.m_Property);
                refresh |= managed.has_value() != state.ManagedValid || (managed && managed->Text != state.ManagedValue.ToView());
                state.ManagedValid = managed.has_value();
                if (refresh)
                    state.ManagedValue = managed ? FString(managed->Text) : FString();
            }
            if (list && changed)
                state.Chart.Empty();
            if (list)
                ProjectRows(widget, state, refresh);
            else if (refresh)
            {
                state.Chart.Empty();
                if (!data.m_Source.empty() || !data.m_Property.empty())
                    ProjectValue(widget, state, managed.value_or(Value{}));
            }
            updates += refresh;
        }
        std::erase_if(m_States, [](const auto& pair)
                      { return !pair.second.Seen; });
        return updates;
    }
    void UIDataLayer::ProcessInput(Scene& scene, glm::vec2 mouse, bool pressed, bool consumed)
    {
        m_Mouse = mouse;
        for (auto&& [id, data, rect] : scene.GetAllEntitiesWith<UIDataComponent, UIResolvedRectComponent>().each())
        {
            auto it = m_States.find(id);
            if (it == m_States.end())
                continue;
            auto& state = it->second;
            Entity widget{ id, &scene };
            if (state.ScrollView && widget.HasComponent<UIScrollViewComponent>())
                ProjectRows(widget, state, false); // wheel may have changed the first slot this frame
            const auto local = (mouse - rect.m_Position) / rect.m_Scale;
            const auto size = rect.m_Size / rect.m_Scale;
            const bool over = !consumed && state.Contains(mouse);
            const auto previous = state.Hovered;
            state.Hovered.reset();
            state.PointerOver = over;
            if (!over)
            {
                state.Dismissed = false;
                continue;
            }
            if (!state.ScrollView || !(size.x > 8) || local.x >= size.x - 8)
                continue;
            if (local.y < state.Header())
            {
                if (pressed)
                {
                    const auto column = std::min(state.Columns.Num() - 1, static_cast<i32>((local.x / (size.x - 8)) * static_cast<f32>(state.Columns.Num())));
                    data.m_Descending = data.m_SortColumn == column && !data.m_Descending;
                    data.m_SortColumn = column;
                    state.Binding = data;
                    ProjectRows(widget, state, true);
                    consumed = true;
                }
            }
            else if (const auto index = state.Window.Hit(local.y - state.Header()))
            {
                state.Hovered = state.Order[static_cast<i32>(*index)].Key;
                if (pressed)
                {
                    state.Selected = state.Hovered;
                    scene.GetUINavigation().SetFocus(widget.GetUUID());
                    consumed = true;
                }
            }
            if (state.Hovered != previous)
                state.Dismissed = false;
        }
    }

    bool UIDataLayer::MoveSelection(Entity widget, i32 direction)
    {
        auto it = m_States.find(widget);
        if (it == m_States.end() || !widget.HasComponent<UIScrollViewComponent>() || !widget.HasComponent<UIResolvedRectComponent>())
            return false;
        auto& state = it->second;
        if (!state.ScrollView || !state.Window.Count)
            return false;
        i32 index = static_cast<i32>(state.Window.First);
        if (state.Selected)
        {
            const auto* begin = state.Order.GetData();
            const auto* end = begin + state.Order.Num();
            if (const auto* row = std::find_if(begin, end, [&](UIRecord item)
                                               { return item.Key == state.Selected; });
                row != end)
                index = static_cast<i32>(row - begin) + direction;
        }
        if (index < 0 || index >= state.Order.Num())
            return false; // allow focus to leave at the ends
        state.Selected = state.Order[index].Key;
        const auto& window = state.Window;
        const f32 top = static_cast<f32>(index) * window.RowHeight;
        auto& scroll = widget.GetComponent<UIScrollViewComponent>().m_ScrollPosition.y;
        scroll = std::min(top, std::max(scroll, top + window.RowHeight - window.ViewportHeight));
        ProjectRows(widget, state, false);
        state.Hovered.reset();
        state.PointerOver = false;
        return true;
    }

    void UIDataLayer::Dismiss()
    {
        for (auto& [id, state] : m_States)
            state.Dismissed = state.PointerOver;
    }
} // namespace OloEngine
