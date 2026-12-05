#include "OloEnginePCH.h"
#include "GameModuleInspector.h"

#include "UndoRedo/GameComponentCommands.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Scene.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>

namespace OloEngine::GameModuleInspector
{
    namespace
    {
        // The scalar bounds applied to each component of a vector field, as the scene
        // loader clamps each component of a Clamp-annotated glm::vec3/vec4.
        void ClampComponents(const GameFieldInfo& field, f32* values, int count)
        {
            for (int i = 0; i < count; ++i)
            {
                if (!std::isfinite(values[i]))
                    values[i] = field.HasMin ? static_cast<f32>(field.Min) : 0.0f;
                if (field.HasMin)
                    values[i] = std::max(values[i], static_cast<f32>(field.Min));
                if (field.HasMax)
                    values[i] = std::min(values[i], static_cast<f32>(field.Max));
            }
        }

        // Draws one field. Returns true when the widget changed the value this frame.
        bool DrawField(const GameFieldInfo& field, void* value)
        {
            const char* label = field.Name.c_str();
            const f32 lower = field.HasMin ? static_cast<f32>(field.Min) : 0.0f;
            const f32 upper = field.HasMax ? static_cast<f32>(field.Max) : 0.0f;
            // ImGui clamps a drag only when BOTH bounds are given (min < max); a
            // one-sided bound is applied by hand after the edit, like the scene loader.
            const bool bounded = field.HasMin && field.HasMax;

            switch (field.Type)
            {
                case GameFieldType::Bool:
                    return ImGui::Checkbox(label, static_cast<bool*>(value));
                case GameFieldType::Float:
                {
                    auto* number = static_cast<f32*>(value);
                    const bool changed = ImGui::DragFloat(label, number, 0.05f, bounded ? lower : 0.0f, bounded ? upper : 0.0f, "%.3f",
                                                          bounded ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None);
                    if (changed)
                    {
                        if (!std::isfinite(*number))
                            *number = lower;
                        if (field.HasMin)
                            *number = std::max(*number, lower);
                        if (field.HasMax)
                            *number = std::min(*number, upper);
                    }
                    return changed;
                }
                case GameFieldType::Int:
                {
                    auto* number = static_cast<i32*>(value);
                    const bool changed = ImGui::DragInt(label, number, 1.0f, bounded ? static_cast<i32>(field.Min) : 0,
                                                        bounded ? static_cast<i32>(field.Max) : 0, "%d",
                                                        bounded ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None);
                    if (changed)
                    {
                        if (field.HasMin)
                            *number = std::max(*number, static_cast<i32>(field.Min));
                        if (field.HasMax)
                            *number = std::min(*number, static_cast<i32>(field.Max));
                    }
                    return changed;
                }
                case GameFieldType::UInt:
                {
                    auto* number = static_cast<u32*>(value);
                    const u32 minimum = field.HasMin ? static_cast<u32>(std::max(field.Min, 0.0)) : 0u;
                    const u32 maximum = field.HasMax ? static_cast<u32>(std::max(field.Max, 0.0)) : std::numeric_limits<u32>::max();
                    const bool changed = ImGui::DragScalar(label, ImGuiDataType_U32, number, 1.0f, &minimum, &maximum, "%u",
                                                           ImGuiSliderFlags_AlwaysClamp);
                    if (changed)
                        *number = std::clamp(*number, minimum, maximum);
                    return changed;
                }
                case GameFieldType::U64:
                {
                    // Ids and handles: shown, never typed in.
                    ImGui::BeginDisabled();
                    ImGui::InputScalar(label, ImGuiDataType_U64, value, nullptr, nullptr, "%llu", ImGuiInputTextFlags_ReadOnly);
                    ImGui::EndDisabled();
                    return false;
                }
                case GameFieldType::Vec2:
                    return ImGui::DragFloat2(label, static_cast<f32*>(value), 0.05f);
                case GameFieldType::Vec3:
                case GameFieldType::Vec4:
                {
                    const int count = field.Type == GameFieldType::Vec3 ? 3 : 4;
                    auto* values = static_cast<f32*>(value);
                    const bool changed = count == 3 ? ImGui::DragFloat3(label, values, 0.05f, bounded ? lower : 0.0f, bounded ? upper : 0.0f)
                                                    : ImGui::DragFloat4(label, values, 0.05f, bounded ? lower : 0.0f, bounded ? upper : 0.0f);
                    if (changed)
                        ClampComponents(field, values, count);
                    return changed;
                }
                case GameFieldType::String:
                    return ImGui::InputText(label, static_cast<std::string*>(value));
                case GameFieldType::Unsupported:
                    break;
            }
            return false;
        }

        // The state of the component when the user started the edit in progress, so
        // one drag is one undo step. Only one widget can be active at a time, so one
        // slot is enough. Scene and history are kept so an edit whose widget stops
        // being drawn (another entity selected, the drawer closed) is still finished
        // against the entity it changed.
        struct PendingEdit
        {
            u64 Entity = 0;
            std::string Component;
            std::shared_ptr<void> Before;
            Ref<Scene> EditScene;
            CommandHistory* History = nullptr;
            ImGuiID Widget = 0;
            bool Changed = false;
            u64 LastFrameDrawn = 0;
        };

        PendingEdit& ActiveEdit()
        {
            static PendingEdit s_Edit;
            return s_Edit;
        }

        void PushEdit(CommandHistory& history, const Ref<Scene>& scene, Entity entity, const GameComponentInfo& info,
                      std::shared_ptr<void> before)
        {
            history.PushAlreadyExecuted(MakeEditGameComponentCommand(scene, entity, info, std::move(before)));
        }

        // Pushes the pending edit if it changed anything, then empties the slot.
        void RecordPendingEdit(PendingEdit& edit)
        {
            if (edit.Changed && edit.History && edit.EditScene && edit.Before)
            {
                const auto entity = edit.EditScene->TryGetEntityWithUUID(UUID(edit.Entity));
                const GameComponentInfo* info = GameModuleHost::FindActiveComponent(edit.Component);
                if (entity && info && info->Has(*entity))
                    PushEdit(*edit.History, edit.EditScene, *entity, *info, std::move(edit.Before));
            }
            edit = {};
        }

        // An edit whose widget was not drawn this frame and is no longer active: its
        // entity was deselected or its drawer closed mid-edit (a string field keeps
        // its new text without a deactivation event). Finished here, against the
        // scene and entity it changed, so the change is not left without an undo step.
        void FinishOrphanedEdit()
        {
            PendingEdit& edit = ActiveEdit();
            if (!edit.Before || edit.LastFrameDrawn == static_cast<u64>(ImGui::GetFrameCount()))
                return;
            if (ImGui::GetActiveID() == edit.Widget && edit.Widget != 0)
                return;
            RecordPendingEdit(edit);
        }

        // An item becomes active only on a frame with a mouse button or key press,
        // so only such a frame needs the pre-edit state. Without this the drawer
        // copied the component once per field on every frame it was visible.
        bool AnyPressThisFrame()
        {
            for (int button = 0; button < ImGuiMouseButton_COUNT; ++button)
            {
                if (ImGui::IsMouseClicked(button))
                    return true;
            }
            for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key)
            {
                if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false))
                    return true;
            }
            return false;
        }

        void DrawFields(const GameComponentInfo& info, Entity entity, const Ref<Scene>& scene, CommandHistory* history)
        {
            void* component = info.TryGet(entity);
            if (!component)
                return;
            if (info.Fields.empty())
            {
                ImGui::TextDisabled("(no fields)");
                return;
            }

            // The component as it was before any widget below runs this frame: the
            // undo "before" state for whichever field the press activates.
            std::shared_ptr<void> beforeThisFrame = history && AnyPressThisFrame() ? info.Snapshot(entity) : nullptr;

            for (const GameFieldInfo& field : info.Fields)
            {
                ImGui::PushID(field.Name.c_str());
                if (field.Type == GameFieldType::Unsupported || !field.Access)
                {
                    // Saved with the scene like any other field; this drawer just has
                    // no widget for its type. Say so instead of hiding the field.
                    ImGui::TextDisabled("%s  (not editable in the inspector)", field.Name.c_str());
                    ImGui::PopID();
                    continue;
                }

                void* value = field.Access(component);
                if (field.ReadOnly)
                {
                    // Runtime state, owned by the module's systems: visible, never edited.
                    ImGui::BeginDisabled();
                    DrawField(field, value);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Runtime state written by the game module; not saved with the scene.");
                    ImGui::PopID();
                    continue;
                }

                const bool changed = DrawField(field, value);

                if (history)
                {
                    PendingEdit& edit = ActiveEdit();
                    const bool mine = edit.Entity == static_cast<u64>(entity.GetUUID()) && edit.Component == info.Name;
                    if (ImGui::IsItemActivated())
                    {
                        edit = {};
                        edit.Entity = static_cast<u64>(entity.GetUUID());
                        edit.Component = info.Name;
                        edit.Before = beforeThisFrame;
                        edit.EditScene = scene;
                        edit.History = history;
                        edit.Widget = ImGui::GetItemID();
                    }
                    if (ImGui::IsItemActive() && edit.Widget == ImGui::GetItemID())
                    {
                        edit.LastFrameDrawn = static_cast<u64>(ImGui::GetFrameCount());
                        edit.Changed = edit.Changed || changed;
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit() && edit.Before && mine)
                    {
                        PushEdit(*history, scene, entity, info, std::move(edit.Before));
                        edit = {};
                    }
                    else if (ImGui::IsItemDeactivated() && edit.Entity == static_cast<u64>(entity.GetUUID()) && edit.Component == info.Name)
                    {
                        edit = {}; // focused and left without a change: nothing to undo
                    }
                }
                ImGui::PopID();
            }
        }
    } // namespace

    void FinishPendingEdit()
    {
        FinishOrphanedEdit();
    }

    void DiscardPendingEdit()
    {
        ActiveEdit() = {};
    }

    void SettlePendingEdit()
    {
        PendingEdit& edit = ActiveEdit();
        if (!edit.Before)
            return;
        // End the drag too, so the widget does not go on editing a document that is
        // about to change hands.
        if (ImGui::GetCurrentContext() && edit.Widget != 0 && ImGui::GetActiveID() == edit.Widget)
            ImGui::ClearActiveID();
        RecordPendingEdit(edit);
    }

    void DrawComponents(Entity entity, const Ref<Scene>& scene, CommandHistory* history)
    {
        const ImGuiTreeNodeFlags treeNodeFlags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth |
                                                 ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding;

        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            if (!info.Has(entity))
                continue;

            ImGui::PushID(info.Name.c_str());
            const ImVec2 contentRegionAvailable = ImGui::GetContentRegionAvail();
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{ 4, 4 });
            const f32 lineHeight = ImGui::GetFontSize() + (::GImGui->Style.FramePadding.y * 2.0f);
            ImGui::Separator();
            const bool open = ImGui::TreeNodeEx("##GameComponent", treeNodeFlags, "%s", info.DisplayName.c_str());
            ImGui::PopStyleVar();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s, from the game module '%s'", info.Name.c_str(), std::string(GameModuleHost::GetActiveName()).c_str());

            ImGui::SameLine(contentRegionAvailable.x - (lineHeight * 0.5f));
            if (ImGui::Button("+", ImVec2{ lineHeight, lineHeight }))
                ImGui::OpenPopup("GameComponentSettings");

            bool removeComponent = false;
            if (ImGui::BeginPopup("GameComponentSettings"))
            {
                if (ImGui::MenuItem("Remove component"))
                    removeComponent = true;
                ImGui::EndPopup();
            }

            if (open)
            {
                DrawFields(info, entity, scene, history);
                ImGui::TreePop();
            }
            ImGui::PopID();

            if (removeComponent)
            {
                // Without a history (Play / Simulate) the same command runs once and is
                // dropped, so a prefab instance still records the removed override.
                if (auto command = MakeRemoveGameComponentCommand(scene, entity, info))
                {
                    if (history)
                        history->Execute(std::move(command));
                    else
                        command->Execute();
                }
            }
        }
    }

    bool DrawAddComponentEntries(Entity entity, const Ref<Scene>& scene, CommandHistory* history)
    {
        bool added = false;
        bool separatorDrawn = false;
        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            if (info.Has(entity))
                continue;
            if (!separatorDrawn)
            {
                // Set the module's components apart from the engine's: they exist only
                // in a binary linked with the module, and the menu should say whose they are.
                ImGui::SeparatorText(std::string(GameModuleHost::GetActiveName()).c_str());
                separatorDrawn = true;
            }
            if (!ImGui::MenuItem(info.DisplayName.c_str()))
                continue;

            // Without a history the same command runs once and is dropped, so a prefab
            // instance still records the added override.
            if (auto command = MakeAddGameComponentCommand(scene, entity, info))
            {
                if (history)
                    history->Execute(std::move(command));
                else
                    command->Execute();
            }
            added = true;
        }
        return added;
    }
} // namespace OloEngine::GameModuleInspector
