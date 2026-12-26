#include "OloEnginePCH.h"
#include "SceneHierarchyPanel.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptGraph.h"
#include "OloEngine/Animation/Retargeting/HumanoidBone.h"
#include "OloEngine/Animation/Retargeting/HumanoidBoneMap.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Terrain/Foliage/FoliageAlphaCoverage.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"

#include <random>
#include <glm/gtc/matrix_transform.hpp>
#include "OloEngine/Scene/Prefab.h"
#include "OloEngine/Audio/AudioEvents/AudioCommandRegistry.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/UI/UI.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/VolumeAsset.h"
#include <fstream>
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomBinding.h"
#include "OloEngine/Groom/GroomBindingBuilder.h"
#include "Groom/GroomBindingAuthoring.h"
#include "UndoRedo/ComponentEditTracker.h"
#include "GameModuleInspector.h"
#include "OloEngine/Groom/GroomBindingCooker.h"
#include "OloEngine/Groom/GroomPreview.h"
#include "OloEngine/Groom/GroomStrandMesh.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetImporter.h"
#include "OloEngine/Asset/SoundConfigAsset.h"
#include "OloEngine/Cinematic/CinematicSystem.h"
#include "OloEngine/Cinematic/CinematicSequence.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Particle/EmissionShapeUtils.h"
#include "OloEngine/Particle/ParticlePresets.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Core/FastRandom.h"
#include "OloEngine/Renderer/LightProbeBaker.h"
#include "OloEngine/Renderer/LightProbeVolumeAsset.h"
#include "OloEngine/Asset/InstancePlacementAsset.h"
#include "OloEngine/Renderer/PathTracing/ReferenceSceneBuilder.h"
#include "OloEngine/Renderer/PathTracing/ReferenceTextureCapture.h"
#include "OloEngine/Scene/SceneLightmapGather.h"
#include "OloEngine/Renderer/ReflectionProbeBaker.h"
#include "OloEngine/Renderer/SkinDiffusion.h"
#include "OloEngine/Renderer/SkinLayeredSpecular.h"
#include "OloEngine/Renderer/SkinProfile.h"
#include "OloEngine/Renderer/SkinTransmission.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/DDGI/DDGIProbeUpdatePass.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Streaming/StreamingRegionSerializer.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraphAsset.h"
#include "OloEngine/Debug/Instrumentor.h"
#include "OloEngine/Animation/MorphTargets/FacialExpressionLibrary.h"
#include "OloEngine/Gameplay/Inventory/InventoryComponents.h"
#include "OloEngine/Gameplay/Inventory/ItemDatabase.h"
#include "OloEngine/Gameplay/Abilities/AbilityComponents.h"
#include "OloEngine/Gameplay/Abilities/Effects/GameplayEffect.h"
#include "OloEngine/Gameplay/Abilities/GameplayAbilitySystem.h"
#include "OloEngine/Gameplay/Progression/ProgressionComponents.h"
#include "OloEngine/Gameplay/Progression/ProgressionSystem.h"
#include "../UndoRedo/EntityCommands.h"
#include "../UndoRedo/ComponentCommands.h"
#include "../UndoRedo/SpecializedCommands.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <cstring>
#include <cctype>
#include <limits>
#include <concepts>
#include <span>
#include <unordered_map>
#include <algorithm>

namespace
{
    // Interprets ImGui drag-drop payload bytes as a UTF-8 path.
    [[nodiscard]] std::filesystem::path PathFromUtf8Payload(const ImGuiPayload& payload)
    {
        auto const* data = static_cast<char const*>(payload.Data);
        auto const* u8data = reinterpret_cast<char8_t const*>(data);
        // Strip trailing NUL if the sender included it in DataSize
        size_t len = static_cast<size_t>(payload.DataSize);
        if (len > 0 && data[len - 1] == '\0')
            --len;
        return std::filesystem::path(std::u8string_view(u8data, len));
    }
} // namespace

namespace OloEngine
{
    // Every DrawComponent<T> instantiation owns its own static map of undo snapshots, and a
    // snapshot is a COPY of the component — so the ModelComponent one owns a Ref<Model> and
    // the texture-bearing ones own Ref<Texture2D>. There is no way to reach a function-local
    // static of a template from outside, so each instantiation registers a clearer here the
    // first time it runs, and ClearComponentEditSnapshots() calls them all.
    //
    // Note this is the same leak species as s_DrawComponentScene further down this file, but
    // wrapped in a container: a scan that looks for `static Ref<GpuType>` declarations cannot
    // see a Ref that lives inside a std::unordered_map's mapped_type. It was the last object
    // still alive at vmaDestroyAllocator after the rest of the #839 sweep landed.
    using SnapshotClearer = void (*)();

    [[nodiscard]] static std::vector<SnapshotClearer>& DrawComponentSnapshotClearers()
    {
        static std::vector<SnapshotClearer> clearers;
        return clearers;
    }

    SceneHierarchyPanel::SceneHierarchyPanel(const Ref<Scene>& context)
    {
        SetContext(context);
    }

    SceneHierarchyPanel::~SceneHierarchyPanel()
    {
        // The panel dies with EditorLayer during Application's m_LayerStack.Clear(), i.e.
        // before Renderer::Shutdown() — so anything the snapshots pin is released while
        // the graphics context is still alive, which is the deadline that matters (#839).
        ClearComponentEditSnapshots();
        GameModuleInspector::DiscardPendingEdit(); // its slot holds a Ref<Scene> too
    }

    void SceneHierarchyPanel::ClearComponentEditSnapshots()
    {
        for (const SnapshotClearer clear : DrawComponentSnapshotClearers())
        {
            clear();
        }
    }

    void SceneHierarchyPanel::SetContext(const Ref<Scene>& context)
    {
        m_Context = context;
        m_SelectionContext = {};
        m_SelectedEntities.clear();
        // The snapshots are keyed by entity UUID and hold copies of the OUTGOING scene's
        // components; keeping them across a scene swap both leaks that scene's GPU
        // resources and lets a stale "before" state feed the undo stack of a UUID that
        // happens to repeat in the new scene.
        ClearComponentEditSnapshots();
    }

    void SceneHierarchyPanel::OnImGuiRender()
    {
        // Before anything is drawn: a game module field edited on an entity that is
        // no longer shown gets its undo step now (issue #1731).
        GameModuleInspector::FinishPendingEdit();

        ImGui::Begin("Scene Hierarchy");

        if (m_Context)
        {
            // Search / filter bar
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##EntityFilter", "Search entities...", m_FilterText, sizeof(m_FilterText));
            ImGui::Separator();

            const bool hasFilter = m_FilterText[0] != '\0';

            auto caseInsensitiveFind = [](const std::string& haystack, const char* needle) -> bool
            {
                if (!needle[0])
                {
                    return true;
                }
                auto it = std::search(
                    haystack.begin(), haystack.end(),
                    needle, needle + std::strlen(needle),
                    [](char a, char b)
                    { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
                return it != haystack.end();
            };

            m_Context->m_Registry.view<entt::entity>().each([this, hasFilter, &caseInsensitiveFind](const auto e)
                                                            {
                Entity entity{ e, *m_Context };

                // When filtering, show all matching entities flat.
                // Otherwise, only render root entities (children drawn recursively).
                if (!hasFilter && entity.GetParentUUID() != UUID(0))
                {
                    return;
                }

                if (hasFilter)
                {
                    const auto& tag = entity.GetComponent<TagComponent>().Tag;
                    if (!caseInsensitiveFind(tag, m_FilterText))
                    {
                        return;
                    }
                }
                DrawEntityNode(entity); });

            if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered())
            {
                ClearSelection();
            }

            // Drag-and-Drop: drop on empty space to unparent
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
                {
                    UUID droppedUUID = *static_cast<const UUID*>(payload->Data);
                    auto droppedOpt = m_Context->TryGetEntityWithUUID(droppedUUID);
                    if (droppedOpt && droppedOpt->GetParentUUID() != UUID(0))
                    {
                        UUID oldParent = droppedOpt->GetParentUUID();
                        if (Entity parent = droppedOpt->GetParent(); parent)
                        {
                            parent.RemoveChild(*droppedOpt);
                        }
                        if (m_CommandHistory)
                        {
                            m_CommandHistory->PushAlreadyExecuted(std::make_unique<ReparentEntityCommand>(
                                m_Context, droppedUUID, oldParent, UUID(0)));
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // Right-click on blank space (not on an entity item)
            if (ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
            {
                if (ImGui::MenuItem("Create Empty Entity"))
                {
                    if (m_CommandHistory)
                    {
                        m_CommandHistory->Execute(std::make_unique<CreateEntityCommand>(
                            m_Context, "Empty Entity",
                            [this](Entity e)
                            { SetSelectedEntity(e); },
                            [this]()
                            { ClearSelection(); }));
                    }
                    else
                    {
                        SetSelectedEntity(m_Context->CreateEntity("Empty Entity"));
                    }
                }

                if (ImGui::BeginMenu("Create UI"))
                {
                    auto createUICanvasWithUndo = [this]()
                    {
                        if (m_CommandHistory)
                        {
                            m_CommandHistory->Execute(std::make_unique<CreateEntityCommand>(
                                m_Context, "UI Canvas",
                                [this](Entity e)
                                {
                                    e.AddComponent<UICanvasComponent>();
                                    e.AddComponent<UIRectTransformComponent>();
                                    SetSelectedEntity(e);
                                },
                                [this]()
                                { ClearSelection(); }));
                        }
                        else
                        {
                            auto canvas = m_Context->CreateEntity("UI Canvas");
                            canvas.AddComponent<UICanvasComponent>();
                            canvas.AddComponent<UIRectTransformComponent>();
                            SetSelectedEntity(canvas);
                        }
                    };

                    auto createUIWidgetWithUndo = [this](const char* name, auto addComponentFn)
                    {
                        if (m_CommandHistory)
                        {
                            m_CommandHistory->Execute(std::make_unique<CreateEntityCommand>(
                                m_Context, name,
                                [this, addComponentFn](Entity e)
                                {
                                    e.AddComponent<UIRectTransformComponent>();
                                    addComponentFn(e);
                                    Entity canvas = FindOrCreateCanvas();
                                    e.SetParent(canvas);
                                    SetSelectedEntity(e);
                                },
                                [this]()
                                { ClearSelection(); }));
                        }
                        else
                        {
                            auto widget = CreateUIWidget(name);
                            addComponentFn(widget);
                            SetSelectedEntity(widget);
                        }
                    };

                    if (ImGui::MenuItem("UI Canvas"))
                    {
                        createUICanvasWithUndo();
                    }

                    ImGui::Separator();

                    if (ImGui::MenuItem("Panel"))
                    {
                        createUIWidgetWithUndo("UI Panel", [](Entity e)
                                               { e.AddComponent<UIPanelComponent>(); });
                    }

                    if (ImGui::MenuItem("Text"))
                    {
                        createUIWidgetWithUndo("UI Text", [](Entity e)
                                               { e.AddComponent<UITextComponent>(); });
                    }

                    if (ImGui::MenuItem("Image"))
                    {
                        createUIWidgetWithUndo("UI Image", [](Entity e)
                                               { e.AddComponent<UIImageComponent>(); });
                    }

                    if (ImGui::MenuItem("Button"))
                    {
                        createUIWidgetWithUndo("UI Button", [](Entity e)
                                               { e.AddComponent<UIButtonComponent>(); });
                    }

                    if (ImGui::MenuItem("Slider"))
                    {
                        createUIWidgetWithUndo("UI Slider", [](Entity e)
                                               { e.AddComponent<UISliderComponent>(); });
                    }

                    if (ImGui::MenuItem("Checkbox"))
                    {
                        createUIWidgetWithUndo("UI Checkbox", [](Entity e)
                                               { e.AddComponent<UICheckboxComponent>(); });
                    }

                    if (ImGui::MenuItem("Toggle"))
                    {
                        createUIWidgetWithUndo("UI Toggle", [](Entity e)
                                               { e.AddComponent<UIToggleComponent>(); });
                    }

                    if (ImGui::MenuItem("Progress Bar"))
                    {
                        createUIWidgetWithUndo("UI Progress Bar", [](Entity e)
                                               { e.AddComponent<UIProgressBarComponent>(); });
                    }

                    if (ImGui::MenuItem("Input Field"))
                    {
                        createUIWidgetWithUndo("UI Input Field", [](Entity e)
                                               { e.AddComponent<UIInputFieldComponent>(); });
                    }

                    if (ImGui::MenuItem("Dropdown"))
                    {
                        createUIWidgetWithUndo("UI Dropdown", [](Entity e)
                                               { e.AddComponent<UIDropdownComponent>(); });
                    }

                    if (ImGui::MenuItem("Scroll View"))
                    {
                        createUIWidgetWithUndo("UI Scroll View", [](Entity e)
                                               { e.AddComponent<UIScrollViewComponent>(); });
                    }

                    if (ImGui::MenuItem("Grid Layout"))
                    {
                        createUIWidgetWithUndo("UI Grid Layout", [](Entity e)
                                               { e.AddComponent<UIGridLayoutComponent>(); });
                    }

                    ImGui::EndMenu();
                }

                ImGui::EndPopup();
            }
        }

        ImGui::End();

        ImGui::Begin("Properties");
        if (m_SelectionContext && m_SelectedEntities.size() <= 1)
        {
            DrawComponents(m_SelectionContext);
        }
        else if (m_SelectedEntities.size() > 1)
        {
            ImGui::TextDisabled("%zu entities selected", m_SelectedEntities.size());
        }
        else
        {
            // No additional handling required.
        }

        ImGui::End();
    }

    void SceneHierarchyPanel::SetSelectedEntity(const Entity entity)
    {
        m_SelectionContext = entity;
        m_SelectedEntities.clear();
        if (entity)
        {
            m_SelectedEntities.push_back(entity);
        }
    }

    void SceneHierarchyPanel::ClearSelection()
    {
        m_SelectionContext = {};
        m_SelectedEntities.clear();
    }

    void SceneHierarchyPanel::ToggleEntitySelection(Entity entity)
    {
        if (!entity)
        {
            return;
        }

        if (auto it = std::ranges::find(m_SelectedEntities, entity); it != m_SelectedEntities.end())
        {
            m_SelectedEntities.erase(it);
            m_SelectionContext = m_SelectedEntities.empty() ? Entity{} : m_SelectedEntities.back();
        }
        else
        {
            m_SelectedEntities.push_back(entity);
            m_SelectionContext = entity;
        }
    }

    void SceneHierarchyPanel::DeleteSelectedEntities()
    {
        if (m_SelectedEntities.empty())
        {
            return;
        }

        if (m_CommandHistory && m_SelectedEntities.size() > 1)
        {
            auto compound = std::make_unique<CompoundCommand>("Delete " + std::to_string(m_SelectedEntities.size()) + " Entities");
            for (auto& entity : m_SelectedEntities)
            {
                compound->Add(std::make_unique<DeleteEntityCommand>(
                    m_Context, entity,
                    [this]()
                    { ClearSelection(); },
                    [this](Entity restored)
                    { SetSelectedEntity(restored); }));
            }
            m_CommandHistory->Execute(std::move(compound));
            ClearSelection();
        }
        else if (m_SelectedEntities.size() == 1)
        {
            Entity entity = m_SelectedEntities[0];
            if (m_CommandHistory)
            {
                m_CommandHistory->Execute(std::make_unique<DeleteEntityCommand>(
                    m_Context, entity,
                    [this]()
                    { ClearSelection(); },
                    [this](Entity restored)
                    { SetSelectedEntity(restored); }));
            }
            else
            {
                m_Context->DestroyEntity(entity);
                ClearSelection();
            }
        }
        else
        {
            // No additional handling required.
        }
    }

    // ── Groom surface binding helpers (issue #1249) ─────────────────
    //
    void SceneHierarchyPanel::BuildGroomBinding(Entity entity, GroomBindingComponent& component)
    {
        if (!m_Context)
        {
            return;
        }
        Entity targetEntity =
            component.m_TargetEntity != 0 ? m_Context->GetEntityByUUID(component.m_TargetEntity) : entity;

        // One implementation, shared with olo_groom_bind. A second bind path
        // that differed by the search radius, the output directory or which
        // space the roots were projected in would be the same class of bug this
        // feature exists to prevent, wearing different clothes.
        const auto outcome =
            GroomAuthoring::BuildAndImportBinding(*m_Context, entity, targetEntity, m_GroomBindSearchRadius);
        if (!outcome.m_Ok)
        {
            OLO_ERROR("Build binding failed: {}", outcome.m_Reason);
            return;
        }
        component.m_Binding = outcome.m_Binding;

        // Reported at INFO with the numbers, not silently: "it bound" is not a
        // result, and the Distant count is the one that says the groom went on
        // the wrong body.
        OLO_INFO("Built groom binding '{}': {} roots ({} exact / {} clamped / {} distant), max rest distance {:.4f}, "
                 "mean {:.4f}, {} on degenerate triangles",
                 outcome.m_RelativePath.generic_string(), outcome.m_Stats.RootsBound, outcome.m_Stats.RootsExact,
                 outcome.m_Stats.RootsClamped, outcome.m_Stats.RootsDistant, outcome.m_Stats.MaxRestDistance,
                 outcome.m_Stats.MeanRestDistance, outcome.m_Stats.RootsOnDegenerateTriangles);
    }

    bool SceneHierarchyPanel::IsEntitySelected(Entity entity) const
    {
        return std::ranges::find(m_SelectedEntities, entity) != m_SelectedEntities.end();
    }

    Entity SceneHierarchyPanel::FindOrCreateCanvas()
    {
        OLO_PROFILE_FUNCTION();
        // Look for an existing canvas entity
        auto view = m_Context->GetAllEntitiesWith<UICanvasComponent>();
        if (auto it = view.begin(); it != view.end())
        {
            return Entity{ *it, m_Context.get() };
        }

        // None found — create a new canvas
        auto canvas = m_Context->CreateEntity("UI Canvas");
        canvas.AddComponent<UICanvasComponent>();
        canvas.AddComponent<UIRectTransformComponent>();
        return canvas;
    }

    Entity SceneHierarchyPanel::CreateUIWidget(const std::string& name)
    {
        OLO_PROFILE_FUNCTION();
        Entity canvas = FindOrCreateCanvas();
        auto widget = m_Context->CreateEntity(name);
        widget.AddComponent<UIRectTransformComponent>();
        widget.SetParent(canvas);
        return widget;
    }

    void SceneHierarchyPanel::CollectVisualOrder(Entity entity, std::vector<Entity>& out) const
    {
        out.push_back(entity);
        for (const UUID& childUUID : entity.Children())
        {
            auto childOpt = m_Context->TryGetEntityWithUUID(childUUID);
            if (childOpt)
            {
                CollectVisualOrder(*childOpt, out);
            }
        }
    }

    // Helper: revert a list of component overrides on a prefab instance
    static void RevertComponentList(const Ref<Prefab>& prefab, Entity entity,
                                    const std::unordered_set<std::string>& componentNames)
    {
        auto copy = componentNames;
        for (const auto& compName : copy)
            prefab->RevertComponent(entity, compName);
    }

    // Helper: apply a list of component overrides from instance to prefab
    static void ApplyComponentList(Ref<Prefab>& prefab, Entity entity,
                                   const std::unordered_set<std::string>& componentNames)
    {
        auto copy = componentNames;
        for (const auto& compName : copy)
            prefab->ApplyComponentToPrefab(entity, compName);
    }

    void SceneHierarchyPanel::DrawEntityNode(Entity entity)
    {
        auto& tagComponent = entity.GetComponent<TagComponent>();
        auto& tag = tagComponent.Tag;

        ImGuiTreeNodeFlags flags = (IsEntitySelected(entity) ? ImGuiTreeNodeFlags_Selected : 0) | ImGuiTreeNodeFlags_OpenOnArrow;
        flags |= ImGuiTreeNodeFlags_SpanAvailWidth;

        // Mark as leaf if entity has no children
        const auto& children = entity.Children();
        if (children.IsEmpty())
        {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        // Visual indicator for prefab instances
        bool isPrefabInstance = entity.HasComponent<PrefabComponent>() && entity.GetComponent<PrefabComponent>().IsValid();
        if (isPrefabInstance)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.7f, 1.0f, 1.0f));
        }

        bool opened = ImGui::TreeNodeEx((void*)static_cast<u64>(static_cast<u32>(entity)), flags, tag.c_str());

        if (isPrefabInstance)
        {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemClicked())
        {
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            const bool shift = ImGui::GetIO().KeyShift;

            if (ctrl)
            {
                ToggleEntitySelection(entity);
            }
            else if (shift && m_SelectionContext)
            {
                // Shift+click: select range between last clicked and this entity
                // Collect visible entities in visual (tree) order
                std::vector<Entity> visible;
                m_Context->m_Registry.view<entt::entity>().each([this, &visible](const auto e)
                                                                {
                    Entity ent{ e, *m_Context };
                    if (ent.GetParentUUID() == UUID(0))
                    {
                        CollectVisualOrder(ent, visible);
                    } });

                auto itA = std::ranges::find(visible, m_SelectionContext);
                auto itB = std::ranges::find(visible, entity);
                if (itA != visible.end() && itB != visible.end())
                {
                    if (itA > itB)
                    {
                        std::swap(itA, itB);
                    }
                    m_SelectedEntities.clear();
                    for (auto it = itA; it <= itB; ++it)
                    {
                        m_SelectedEntities.push_back(*it);
                    }
                    m_SelectionContext = entity;
                }
            }
            else
            {
                // Regular click: single select
                SetSelectedEntity(entity);
            }
        }

        bool entityDeleted = false;
        bool deleteAll = false;
        ImGui::PushID(static_cast<int>(static_cast<u32>(entity)));
        if (ImGui::BeginPopupContextItem("##EntityCtx"))
        {
            if (ImGui::MenuItem("Rename"))
            {
                m_RenamingEntityUUID = entity.GetUUID();
                m_RenameOldName = tag;
            }

            if (ImGui::MenuItem("Delete Entity"))
            {
                entityDeleted = true;
            }

            if (m_SelectedEntities.size() > 1 && IsEntitySelected(entity))
            {
                if (ImGui::MenuItem("Delete All Selected"))
                {
                    deleteAll = true;
                }
            }

            if (entity.GetParentUUID() != UUID(0))
            {
                if (ImGui::MenuItem("Unparent"))
                {
                    UUID oldParentUUID = entity.GetParentUUID();
                    if (Entity parent = entity.GetParent(); parent)
                    {
                        parent.RemoveChild(entity);
                    }
                    if (m_CommandHistory)
                    {
                        m_CommandHistory->PushAlreadyExecuted(std::make_unique<ReparentEntityCommand>(
                            m_Context, entity.GetUUID(), oldParentUUID, UUID(0)));
                    }
                }
            }

            ImGui::Separator();

            if (ImGui::MenuItem("Save as Prefab"))
            {
                const auto& entityTag = entity.GetComponent<TagComponent>().Tag;
                // PrefabSerializer creates the folder; a failure to (a file named
                // "prefabs", no permission) comes back as a failed save below.
                std::filesystem::path prefabDir = Project::GetAssetDirectory() / "prefabs";
                std::filesystem::path prefabPath = prefabDir / (entityTag + ".oloprefab");

                // Create and populate the prefab
                Ref<Prefab> prefab = Ref<Prefab>::Create();
                AssetHandle handle = AssetManager::AddMemoryOnlyAsset(prefab);
                prefab->Create(entity, false);

                // Register with asset system and serialize to disk
                auto* editorManager = static_cast<EditorAssetManager*>(
                    Project::GetActive()->GetAssetManager().get());
                // Project-relative, like every registry key ("Assets/prefabs/X.oloprefab").
                auto relativePath = editorManager->GetRelativePath(prefabPath);

                AssetMetadata metadata;
                metadata.Handle = handle;
                metadata.FilePath = relativePath;
                metadata.Type = AssetType::Prefab;
                metadata.IsDataLoaded = true;

                // Written before it is registered: a prefab whose file could not be
                // written must not reach the registry, and the entity must not
                // become an instance of it.
                // A path under a cache/ directory is git-ignored derived data (#1664): an
                // authored prefab there could not keep its handle, so it is refused before
                // anything is written.
                const bool underCache = AssetRegistry::IsCacheArtefact(relativePath);
                if (underCache)
                    OLO_CORE_ERROR("Not saving prefab '{}': it is under a cache/ directory, which is git-ignored derived "
                                   "data and cannot hold an authored asset; '{}' is unchanged",
                                   prefabPath.string(), entityTag);
                const bool written = !underCache && AssetImporter::Serialize(metadata, prefab);
                const bool saved = written && editorManager->SetMetadata(handle, metadata);
                if (!saved)
                {
                    AssetManager::RemoveAsset(handle);
                    if (written)
                        OLO_CORE_ERROR("Wrote prefab '{}', but the asset registry refused it (see the error above); it is "
                                       "not registered and '{}' is unchanged",
                                       prefabPath.string(), entityTag);
                    else if (!underCache)
                        OLO_CORE_ERROR("Could not save prefab '{}'; '{}' is unchanged", prefabPath.string(), entityTag);
                }
                else if (!editorManager->SerializeAssetRegistry())
                {
                    OLO_CORE_ERROR("Saved prefab '{}', but the asset registry could not be written: its handle "
                                   "exists only in this session until the next registry write",
                                   prefabPath.string());
                }

                // Mark the source entity as a prefab instance
                if (saved && !entity.HasComponent<PrefabComponent>())
                {
                    if (m_CommandHistory)
                    {
                        auto compound = std::make_unique<CompoundCommand>("Save as Prefab");
                        compound->Add(std::make_unique<AddComponentCommand<PrefabComponent>>(m_Context, entity.GetUUID()));
                        PrefabComponent defaultComp;
                        PrefabComponent initComp(handle, entity.GetUUID());
                        compound->Add(std::make_unique<ComponentChangeCommand<PrefabComponent>>(
                            m_Context, entity.GetUUID(), defaultComp, initComp, "Init Prefab"));
                        m_CommandHistory->Execute(std::move(compound));
                    }
                    else
                    {
                        entity.AddComponent<PrefabComponent>(handle, entity.GetUUID());
                    }
                }

                if (saved)
                    OLO_CORE_INFO("Saved prefab: {}", prefabPath.string());
            }

            // Prefab instance management
            if (isPrefabInstance)
            {
                ImGui::Separator();

                if (ImGui::MenuItem("Update from Prefab"))
                {
                    Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(
                        entity.GetComponent<PrefabComponent>().m_PrefabID);
                    if (prefab)
                    {
                        prefab->UpdateInstanceFromPrefab(entity);
                        OLO_CORE_INFO("Updated instance '{}' from prefab", tag);
                    }
                }

                if (ImGui::MenuItem("Revert All Overrides"))
                {
                    auto& pc = entity.GetComponent<PrefabComponent>();
                    Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(pc.m_PrefabID);
                    if (prefab)
                    {
                        RevertComponentList(prefab, entity, pc.GetOverriddenComponents());
                        RevertComponentList(prefab, entity, pc.GetAddedComponents());
                        RevertComponentList(prefab, entity, pc.GetRemovedComponents());
                        pc.ClearAllOverrides();
                        OLO_CORE_INFO("Reverted all overrides on '{}'", tag);
                    }
                }

                if (entity.GetComponent<PrefabComponent>().HasAnyOverrides())
                {
                    if (ImGui::MenuItem("Apply All Overrides to Prefab"))
                    {
                        auto& pc = entity.GetComponent<PrefabComponent>();
                        Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(pc.m_PrefabID);
                        if (prefab)
                        {
                            ApplyComponentList(prefab, entity, pc.GetOverriddenComponents());
                            ApplyComponentList(prefab, entity, pc.GetAddedComponents());
                            ApplyComponentList(prefab, entity, pc.GetRemovedComponents());
                            pc.ClearAllOverrides();
                            OLO_CORE_INFO("Applied all overrides from '{}' to prefab", tag);
                        }
                    }
                }
            }

            ImGui::EndPopup();
        }
        ImGui::PopID();

        // Drag-and-Drop: source
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
        {
            UUID entityUUID = entity.GetUUID();
            ImGui::SetDragDropPayload("ENTITY_REPARENT", &entityUUID, sizeof(UUID));
            ImGui::Text("%s", tag.c_str());
            ImGui::EndDragDropSource();
        }

        // Drag-and-Drop: target
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
            {
                UUID droppedUUID = *static_cast<const UUID*>(payload->Data);
                auto droppedOpt = m_Context->TryGetEntityWithUUID(droppedUUID);
                if (droppedOpt && *droppedOpt != entity && !droppedOpt->WouldCreateCycleWith(entity))
                {
                    UUID oldParent = droppedOpt->GetParentUUID();
                    droppedOpt->SetParent(entity);
                    if (m_CommandHistory)
                    {
                        m_CommandHistory->PushAlreadyExecuted(std::make_unique<ReparentEntityCommand>(
                            m_Context, droppedUUID, oldParent, entity.GetUUID()));
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (m_RenamingEntityUUID == entity.GetUUID())
        {
            char buffer[256];
            ::memset(buffer, 0, sizeof(buffer));
            std::strncpy(buffer, tag.c_str(), sizeof(buffer) - 1);
            if (ImGui::InputText("##Tag", buffer, sizeof(buffer)))
            {
                std::string oldTag = tag;
                tag = std::string(buffer);
                m_Context->UpdateEntityName(entity, oldTag, tag);
            }

            if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered())
            {
                m_RenamingEntityUUID = UUID(0);
                if (m_CommandHistory && tag != m_RenameOldName)
                {
                    m_CommandHistory->PushAlreadyExecuted(std::make_unique<RenameEntityCommand>(
                        m_Context, entity.GetUUID(), m_RenameOldName, tag));
                }
            }
        }

        if (opened && !children.IsEmpty())
        {
            for (const UUID& childUUID : children)
            {
                auto childOpt = m_Context->TryGetEntityWithUUID(childUUID);
                if (childOpt)
                {
                    DrawEntityNode(*childOpt);
                }
            }
            ImGui::TreePop();
        }

        if (deleteAll)
        {
            DeleteSelectedEntities();
        }
        else if (entityDeleted)
        {
            if (m_CommandHistory)
            {
                m_CommandHistory->Execute(std::make_unique<DeleteEntityCommand>(
                    m_Context, entity,
                    [this]()
                    { ClearSelection(); },
                    [this](Entity restored)
                    { SetSelectedEntity(restored); }));
            }
            else
            {
                m_Context->DestroyEntity(entity);
            }

            if (m_SelectionContext == entity)
            {
                ClearSelection();
            }
        }
        else
        {
            // No additional handling required.
        }
    }

    static void DrawVec3Control(const std::string& label, glm::vec3& values, const f32 resetValue = 0.0f, const f32 columnWidth = 100.0f)
    {
        ImGuiIO& io = ImGui::GetIO();
        const auto boldFont = io.Fonts->Fonts[0];

        ImGui::PushID(label.c_str());

        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, columnWidth);
        ImGui::Text(label.c_str());
        ImGui::NextColumn();

        ImGui::PushMultiItemsWidths(3, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{ 0, 0 });

        const f32 lineHeight = ImGui::GetFontSize() + (::GImGui->Style.FramePadding.y * 2.0f);
        const ImVec2 buttonSize = { lineHeight + 3.0f, lineHeight };

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{ 0.8f, 0.1f, 0.15f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4{ 0.9f, 0.2f, 0.2f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4{ 0.8f, 0.1f, 0.15f, 1.0f });
        ImGui::PushFont(boldFont);
        if (ImGui::Button("X", buttonSize))
        {
            values.x = resetValue;
        }
        ImGui::PopFont();
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        ImGui::DragFloat("##X", &values.x, 0.1f, 0.0f, 0.0f, "%.2f");
        ImGui::PopItemWidth();
        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{ 0.2f, 0.7f, 0.2f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4{ 0.3f, 0.8f, 0.3f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4{ 0.2f, 0.7f, 0.2f, 1.0f });
        ImGui::PushFont(boldFont);
        if (ImGui::Button("Y", buttonSize))
        {
            values.y = resetValue;
        }
        ImGui::PopFont();
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        ImGui::DragFloat("##Y", &values.y, 0.1f, 0.0f, 0.0f, "%.2f");
        ImGui::PopItemWidth();
        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{ 0.1f, 0.25f, 0.8f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4{ 0.2f, 0.35f, 0.9f, 1.0f });
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4{ 0.1f, 0.25f, 0.8f, 1.0f });
        ImGui::PushFont(boldFont);
        if (ImGui::Button("Z", buttonSize))
        {
            values.z = resetValue;
        }
        ImGui::PopFont();
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        ImGui::DragFloat("##Z", &values.z, 0.1f, 0.0f, 0.0f, "%.2f");
        ImGui::PopItemWidth();

        ImGui::PopStyleVar();

        ImGui::Columns(1);

        ImGui::PopID();
    }

    // ── Curve editor widget for ParticleCurve ──────────────────────────────
    static bool DrawParticleCurveEditor(const char* label, ParticleCurve& curve,
                                        f32 valueMin = 0.0f, f32 valueMax = 1.0f,
                                        ImU32 lineColor = IM_COL32(220, 220, 80, 255))
    {
        OLO_PROFILE_FUNCTION();

        bool modified = false;
        ImGui::PushID(label);

        const f32 canvasWidth = ImGui::GetContentRegionAvail().x;
        constexpr f32 canvasHeight = 100.0f;
        const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        const ImVec2 canvasSize(canvasWidth, canvasHeight);

        ImGui::InvisibleButton("##curve_canvas", canvasSize);
        const bool isHovered = ImGui::IsItemHovered();
        const bool isActive = ImGui::IsItemActive();

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 canvasEnd(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y);

        // Background + border
        drawList->AddRectFilled(canvasPos, canvasEnd, IM_COL32(30, 30, 30, 255));
        drawList->AddRect(canvasPos, canvasEnd, IM_COL32(80, 80, 80, 255));

        // Grid lines (quarters)
        for (int i = 1; i < 4; ++i)
        {
            f32 x = canvasPos.x + canvasSize.x * (static_cast<f32>(i) / 4.0f);
            f32 y = canvasPos.y + canvasSize.y * (static_cast<f32>(i) / 4.0f);
            drawList->AddLine(ImVec2(x, canvasPos.y), ImVec2(x, canvasEnd.y), IM_COL32(50, 50, 50, 255));
            drawList->AddLine(ImVec2(canvasPos.x, y), ImVec2(canvasEnd.x, y), IM_COL32(50, 50, 50, 255));
        }

        const f32 valueRange = valueMax - valueMin;
        auto toScreen = [&canvasPos, &canvasSize, &valueMin, &valueRange](f32 time, f32 value) -> ImVec2
        {
            f32 ny = (valueRange > 0.0f) ? (value - valueMin) / valueRange : 0.5f;
            return { canvasPos.x + time * canvasSize.x,
                     canvasPos.y + (1.0f - ny) * canvasSize.y };
        };
        auto fromScreen = [&canvasPos, &canvasSize, &valueMin, &valueMax, &valueRange](ImVec2 screen) -> std::pair<f32, f32>
        {
            f32 t = (canvasSize.x > 0.0f) ? (screen.x - canvasPos.x) / canvasSize.x : 0.0f;
            f32 ny = (canvasSize.y > 0.0f) ? 1.0f - (screen.y - canvasPos.y) / canvasSize.y : 0.0f;
            return { std::clamp(t, 0.0f, 1.0f),
                     std::clamp(valueMin + ny * valueRange, valueMin, valueMax) };
        };

        // Draw curve as polyline
        if (curve.KeyCount > 0)
        {
            constexpr int numSegments = 128;
            ImVec2 prev = toScreen(0.0f, curve.Evaluate(0.0f));
            for (int s = 1; s <= numSegments; ++s)
            {
                f32 t = static_cast<f32>(s) / static_cast<f32>(numSegments);
                ImVec2 cur = toScreen(t, curve.Evaluate(t));
                drawList->AddLine(prev, cur, lineColor, 1.5f);
                prev = cur;
            }
        }

        // Per-widget drag state stored via static + pointer guard
        static int sDragKey = -1;
        static const void* sDragOwner = nullptr;

        constexpr f32 keyRadius = 5.0f;
        const ImVec2 mousePos = ImGui::GetIO().MousePos;

        // Draw key points and detect hover
        int hoveredKey = -1;
        for (u32 k = 0; k < curve.KeyCount; ++k)
        {
            ImVec2 ks = toScreen(curve.Keys[k].Time, curve.Keys[k].Value);
            if (std::abs(mousePos.x - ks.x) <= keyRadius + 2.0f &&
                std::abs(mousePos.y - ks.y) <= keyRadius + 2.0f)
            {
                hoveredKey = static_cast<int>(k);
            }
            ImU32 col = (hoveredKey == static_cast<int>(k))
                            ? IM_COL32(255, 255, 100, 255)
                            : IM_COL32(220, 220, 220, 255);
            drawList->AddCircleFilled(ks, keyRadius, col);
            drawList->AddCircle(ks, keyRadius, IM_COL32(100, 100, 100, 255));
        }

        // Start drag on left-click
        if (isHovered && hoveredKey >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            sDragKey = hoveredKey;
            sDragOwner = &curve;
        }

        // Drag
        if (sDragKey >= 0 && sDragOwner == &curve && isActive)
        {
            auto [time, value] = fromScreen(mousePos);
            auto dk = static_cast<u32>(sDragKey);
            if (dk == 0)
                time = 0.0f;
            else if (dk == curve.KeyCount - 1)
                time = 1.0f;
            else
                time = std::clamp(time,
                                  curve.Keys[dk - 1].Time + 0.001f,
                                  curve.Keys[dk + 1].Time - 0.001f);
            curve.Keys[dk] = { time, value };
            modified = true;
        }

        // Release drag
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && sDragOwner == &curve)
        {
            sDragKey = -1;
            sDragOwner = nullptr;
        }

        // Right-click: remove key (keep at least 2)
        if (isHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hoveredKey >= 0 && curve.KeyCount > 2)
        {
            auto rk = static_cast<u32>(hoveredKey);
            for (u32 j = rk; j < curve.KeyCount - 1; ++j)
                curve.Keys[j] = curve.Keys[j + 1];
            --curve.KeyCount;
            modified = true;
        }

        // Double-click on empty area: add key (max 8)
        if (isHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoveredKey < 0 && curve.KeyCount < 8)
        {
            auto [time, value] = fromScreen(mousePos);
            u32 insertIdx = curve.KeyCount;
            for (u32 k = 0; k < curve.KeyCount; ++k)
            {
                if (time < curve.Keys[k].Time)
                {
                    insertIdx = k;
                    break;
                }
            }
            for (u32 k = curve.KeyCount; k > insertIdx; --k)
                curve.Keys[k] = curve.Keys[k - 1];
            curve.Keys[insertIdx] = { time, value };
            ++curve.KeyCount;
            modified = true;
        }

        // Value labels at corners
        char buf[16];
        snprintf(buf, sizeof(buf), "%.2f", valueMax);
        drawList->AddText(ImVec2(canvasPos.x + 2, canvasPos.y + 1), IM_COL32(120, 120, 120, 255), buf);
        snprintf(buf, sizeof(buf), "%.2f", valueMin);
        drawList->AddText(ImVec2(canvasPos.x + 2, canvasEnd.y - ImGui::GetFontSize() - 1),
                          IM_COL32(120, 120, 120, 255), buf);

        ImGui::TextDisabled("%s  (dbl-click: add key, right-click: remove key)", label);

        ImGui::PopID();
        return modified;
    }

    // ── Gradient preview bar for ParticleCurve4 ────────────────────────────
    static void DrawGradientBar(const ParticleCurve4& curve, f32 width, f32 height)
    {
        OLO_PROFILE_FUNCTION();

        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        constexpr int segments = 64;
        f32 segW = width / static_cast<f32>(segments);

        for (int i = 0; i < segments; ++i)
        {
            f32 t0 = static_cast<f32>(i) / static_cast<f32>(segments);
            f32 t1 = static_cast<f32>(i + 1) / static_cast<f32>(segments);
            glm::vec4 c0 = curve.Evaluate(t0);
            glm::vec4 c1 = curve.Evaluate(t1);
            auto toCol = [](const glm::vec4& c) -> ImU32
            {
                return IM_COL32(static_cast<int>(std::clamp(c.r, 0.0f, 1.0f) * 255.0f),
                                static_cast<int>(std::clamp(c.g, 0.0f, 1.0f) * 255.0f),
                                static_cast<int>(std::clamp(c.b, 0.0f, 1.0f) * 255.0f),
                                static_cast<int>(std::clamp(c.a, 0.0f, 1.0f) * 255.0f));
            };
            ImVec2 p0(pos.x + segW * static_cast<f32>(i), pos.y);
            ImVec2 p1(pos.x + segW * static_cast<f32>(i + 1), pos.y + height);
            drawList->AddRectFilledMultiColor(p0, p1, toCol(c0), toCol(c1), toCol(c1), toCol(c0));
        }
        drawList->AddRect(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(80, 80, 80, 255));
        ImGui::Dummy(ImVec2(width, height));
    }

    // ── Combined color curve editor for ParticleCurve4 ─────────────────────
    static bool DrawParticleCurve4Editor(const char* label, ParticleCurve4& curve)
    {
        OLO_PROFILE_FUNCTION();

        bool modified = false;
        ImGui::PushID(label);

        // Gradient preview
        DrawGradientBar(curve, ImGui::GetContentRegionAvail().x, 20.0f);

        // Per-channel curve editors in tree nodes
        struct ChannelInfo
        {
            const char* name;
            ParticleCurve* ch;
            ImU32 lineColor;
        };
        ChannelInfo channels[] = {
            { "Red", &curve.R, IM_COL32(255, 80, 80, 255) },
            { "Green", &curve.G, IM_COL32(80, 255, 80, 255) },
            { "Blue", &curve.B, IM_COL32(80, 130, 255, 255) },
            { "Alpha", &curve.A, IM_COL32(200, 200, 200, 255) },
        };
        for (const auto& [name, ch, color] : channels)
        {
            if (ImGui::TreeNode(name))
            {
                modified |= DrawParticleCurveEditor(name, *ch, 0.0f, 1.0f, color);
                ImGui::TreePop();
            }
        }

        ImGui::PopID();
        return modified;
    }

    // File-scope state for undo integration in DrawComponent (set by DrawComponents).
    //
    // Scoped to ONE DrawComponents() call by DrawComponentStateScope below, and that
    // matters: s_DrawComponentScene is a strong Ref, and leaving it set between frames
    // pinned the last scene the Properties panel drew for the rest of the process —
    // every MeshSource, texture and cubemap in it — long past m_LayerStack.Clear().
    // On Vulkan that made closing the editor ABORT rather than exit — every MeshSource
    // and texture in the scene was still live at vmaDestroyAllocator (measured: 12 vertex
    // arrays, 6 textures, 147 MB on the sandbox start scene; 64 vertex arrays on the
    // scene in #839). On GL it was silent. Note the leak only happens once an entity has
    // been selected, because that is what makes the Properties panel call DrawComponents
    // at all. A Ref parked in file-scope state "until the next frame overwrites it" is a
    // leak on the frame that never comes.
    static CommandHistory* s_DrawComponentCmdHistory = nullptr;
    static Ref<Scene> s_DrawComponentScene = nullptr;

    // Clears both on every exit path from DrawComponents(), so the invariant "these are
    // live only for the duration of the call" is enforced by the type system rather than
    // by a trailing assignment somebody can jump over.
    struct DrawComponentStateScope
    {
        DrawComponentStateScope(CommandHistory* history, const Ref<Scene>& scene)
        {
            s_DrawComponentCmdHistory = history;
            s_DrawComponentScene = scene;
        }
        ~DrawComponentStateScope()
        {
            s_DrawComponentCmdHistory = nullptr;
            s_DrawComponentScene = nullptr;
        }
        DrawComponentStateScope(const DrawComponentStateScope&) = delete;
        DrawComponentStateScope& operator=(const DrawComponentStateScope&) = delete;
        DrawComponentStateScope(DrawComponentStateScope&&) = delete;
        DrawComponentStateScope& operator=(DrawComponentStateScope&&) = delete;
    };

    // Compile-time stable component name extraction (no RTTI dependency).
    // Uses a probe type in the OloEngine namespace to calibrate __FUNCSIG__/__PRETTY_FUNCTION__.
    struct ComponentNameProbe_;

    namespace detail
    {
        template<typename T>
        constexpr std::string_view RawComponentSig()
        {
#if defined(_MSC_VER)
            return { __FUNCSIG__, sizeof(__FUNCSIG__) - 1 };
#elif defined(__clang__) || defined(__GNUC__)
            return { __PRETTY_FUNCTION__, sizeof(__PRETTY_FUNCTION__) - 1 };
#endif
        }

        inline constexpr auto kProbeSig = RawComponentSig<ComponentNameProbe_>();
        inline constexpr auto kProbeTarget = std::string_view{ "ComponentNameProbe_" };
        inline constexpr auto kProbePos = kProbeSig.find(kProbeTarget);
        static_assert(kProbePos != std::string_view::npos, "Cannot find probe type in __FUNCSIG__");
        inline constexpr std::size_t kPrefixLen = kProbePos;
        inline constexpr std::size_t kSuffixLen = kProbeSig.size() - kProbePos - kProbeTarget.size();
    } // namespace detail

    template<typename T>
    static std::string GetCanonicalComponentName()
    {
        constexpr auto sig = detail::RawComponentSig<T>();
        constexpr auto fullName = sig.substr(detail::kPrefixLen, sig.size() - detail::kPrefixLen - detail::kSuffixLen);
        // fullName may be "OloEngine::TransformComponent" — extract unqualified name
        constexpr auto lastColon = fullName.rfind(':');
        if constexpr (lastColon != std::string_view::npos)
            return std::string(fullName.substr(lastColon + 1));
        else
            return std::string(fullName);
    }

    // Trait to opt specific trivially-copyable types into value-comparison (operator==)
    // instead of the default byte-level memcmp path.  Specialize to std::true_type for
    // components whose operator== handles semantic equality (e.g., UUID comparison via
    // static_cast) more accurately than raw byte comparison.
    template<typename T>
    struct PreferValueComparison : std::false_type
    {
    };

    template<>
    struct PreferValueComparison<IKTargetComponent> : std::true_type
    {
    };

    // PerceptibleComponent is trivially copyable but has tail padding (i32 + bool
    // → 8 bytes, 3 padding bytes), so the default memcmp path compares
    // indeterminate padding (SonarCloud cpp:S5000). It defines operator==, so use
    // the value-comparison path instead.
    template<>
    struct PreferValueComparison<PerceptibleComponent> : std::true_type
    {
    };

    // TransformComponent carries a mutable runtime-only local-matrix cache that a
    // render pass can repopulate between the undo snapshot and the compare. Its
    // operator== deliberately ignores those cache fields, so use value-comparison
    // to avoid spurious undo entries from stale cache bytes in the memcmp path.
    template<>
    struct PreferValueComparison<TransformComponent> : std::true_type
    {
    };

    // TimeOfDayComponent's Skip-tagged derived outputs (sun/moon directions,
    // elevation, is-night) are rewritten by TimeOfDaySystem::Apply every rendered
    // frame — in edit mode too — so the memcmp path would see churn between the
    // undo snapshot and the compare. Its operator== compares authored fields only.
    template<>
    struct PreferValueComparison<TimeOfDayComponent> : std::true_type
    {
    };

    // WeatherStateComponent's Skip-tagged runtime fields (m_Blended, wetness,
    // transition bookkeeping) are mutated by WeatherSystem every tick. Its
    // operator== compares the authored state machine + presets only.
    template<>
    struct PreferValueComparison<WeatherStateComponent> : std::true_type
    {
    };

    // SailComponent's Skip-tagged runtime readouts (the yard angle, the apparent-
    // wind pair, the two force components, the luffing flag) are rewritten by
    // SailSystem every physics step, and it carries padding around its two bools.
    // Same two reasons as BoidComponent below: the memcmp path would see that
    // churn across the snapshot-to-compare gap and record a phantom undo step for
    // an edit the user made and then reverted, and it would compare indeterminate
    // padding bytes (cpp:S5000). Its operator== compares authored fields only,
    // which is exactly what this trait exists to select (issue #899).
    template<>
    struct PreferValueComparison<SailComponent> : std::true_type
    {
    };

    // CloudscapeComponent is trivially copyable but has padding (bool → f32
    // alignment gaps), so the memcmp path compares indeterminate padding bytes
    // (SonarCloud cpp:S5000 — same as PerceptibleComponent). It defines a
    // member-wise operator==, so use the value-comparison path.
    template<>
    struct PreferValueComparison<CloudscapeComponent> : std::true_type
    {
    };

    // BoidComponent's Skip-tagged runtime fields (m_SteeringForce,
    // m_NeighborCount) are rewritten by BoidSteering every tick, and it carries
    // two padding bytes between m_FaceVelocity and m_Velocity. The memcmp path
    // would therefore both see churn across the snapshot→compare gap (latching
    // isEditing on and never pushing the undo) and compare indeterminate
    // padding (cpp:S5000). Its operator== compares authored fields only.
    template<>
    struct PreferValueComparison<BoidComponent> : std::true_type
    {
    };

    // The two rig components (issue #645) carry Skip-tagged per-tick state —
    // the player's input intent and mouse-delta bookkeeping, the camera's
    // current boom length / smoothed position / bob phase — that PlayerRig and
    // CameraRig rewrite every tick, plus padding around their bool members.
    // Same two reasons as BoidComponent above; their operator== compares
    // authored fields only.
    template<>
    struct PreferValueComparison<PlayerRigComponent> : std::true_type
    {
    };

    template<>
    struct PreferValueComparison<CameraRigComponent> : std::true_type
    {
    };

    // VisualScriptComponent is not trivially copyable at all (it owns a
    // std::map), so DrawComponent's memcmp tier is unavailable and its
    // operator== tier is what runs. The specialization is here for the same
    // reason as the ones above — to state the intent explicitly rather than
    // leave it to a trait check that a later refactor could flip: the component
    // must NEVER be compared byte-wise. The live VM state (current node, latent
    // timers, blackboard values) lives on the per-scene VisualScriptSystem, not
    // in the component, so operator== compares exactly the authored fields and
    // an undo snapshot cannot latch on per-tick churn.
    template<>
    struct PreferValueComparison<VisualScriptComponent> : std::true_type
    {
    };

    // One editable widget per PinType, for a VisualScriptComponent's per-entity
    // variable overrides. Kept out of the lambda purely for readability — the
    // switch is nine cases and the inspector body is long enough already.
    //
    // The value is COERCED to the variable's declared type on every edit rather
    // than trusted: the graph asset may have been re-typed since this scene was
    // saved, and the runtime would otherwise coerce silently at spawn time.
    // Lists overrides whose variable the graph no longer declares, with a Remove
    // button. Runs whenever a graph is assigned — INCLUDING when it declares no
    // variables at all, which is precisely the case where every override present
    // is stale. Scoping this to the has-variables branch made those unreachable.
    /// `graphAsset` is null when the component's handle resolves to nothing (no
    /// graph assigned, or the asset was deleted/renamed). That case is treated as
    /// "declares no variables", so every override shows up as stale and can be
    /// removed — otherwise those keys are invisible in the inspector yet still
    /// serialize into the scene, and the only way to get rid of them is to hand-edit
    /// the .olo file.
    static void DrawVisualScriptStaleOverrides(VisualScriptComponent& component,
                                               const OloEngine::VisualScript::VisualScriptAsset* graphAsset)
    {
        for (auto it = component.m_VariableOverrides.begin(); it != component.m_VariableOverrides.end();)
        {
            if (graphAsset != nullptr && graphAsset->FindVariable(it->first) != nullptr)
            {
                ++it;
                continue;
            }
            ImGui::PushID(it->first.c_str());
            ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1.0f), "%s — not in this graph", it->first.c_str());
            ImGui::SameLine();
            const bool remove = ImGui::SmallButton("Remove");
            ImGui::PopID();
            it = remove ? component.m_VariableOverrides.erase(it) : std::next(it);
        }
    }

    static void DrawVisualScriptOverride(OloEngine::VisualScript::PinValue& value, OloEngine::VisualScript::PinType type)
    {
        using OloEngine::VisualScript::PinType;
        using OloEngine::VisualScript::PinValue;

        if (value.GetType() != type)
        {
            value = value.ConvertTo(type);
        }

        switch (type)
        {
            case PinType::Bool:
            {
                bool v = value.AsBool();
                if (ImGui::Checkbox("##vsov", &v))
                    value = PinValue::MakeBool(v);
                break;
            }
            case PinType::Int:
            {
                i32 v = static_cast<i32>(value.AsInt());
                if (ImGui::DragInt("##vsov", &v))
                    value = PinValue::MakeInt(v);
                break;
            }
            case PinType::Float:
            {
                f32 v = value.AsFloat();
                if (ImGui::DragFloat("##vsov", &v, 0.05f))
                    value = PinValue::MakeFloat(v);
                break;
            }
            case PinType::Vec2:
            {
                glm::vec2 v = value.AsVec2();
                if (ImGui::DragFloat2("##vsov", &v.x, 0.05f))
                    value = PinValue::MakeVec2(v);
                break;
            }
            case PinType::Vec3:
            {
                glm::vec3 v = value.AsVec3();
                if (ImGui::DragFloat3("##vsov", &v.x, 0.05f))
                    value = PinValue::MakeVec3(v);
                break;
            }
            case PinType::Vec4:
            {
                glm::vec4 v = value.AsVec4();
                if (ImGui::DragFloat4("##vsov", &v.x, 0.05f))
                    value = PinValue::MakeVec4(v);
                break;
            }
            case PinType::String:
            {
                char buffer[256] = {};
                const std::string text = value.AsString();
                std::strncpy(buffer, text.c_str(), sizeof(buffer) - 1);
                if (ImGui::InputText("##vsov", buffer, sizeof(buffer)))
                    value = PinValue::MakeString(buffer);
                break;
            }
            case PinType::Entity:
            case PinType::Asset:
            {
                // A UUID is a full-range u64 and ImGui has no 64-bit integer
                // widget; text round-trips it exactly.
                char buffer[32] = {};
                const std::string text = value.ToStorageString();
                std::strncpy(buffer, text.c_str(), sizeof(buffer) - 1);
                if (ImGui::InputText("##vsov", buffer, sizeof(buffer), ImGuiInputTextFlags_CharsDecimal))
                    value = PinValue::FromStorageString(type, buffer);
                break;
            }
            case PinType::Exec:
            case PinType::Any:
                ImGui::TextDisabled("(not overridable)");
                break;
        }
    }

    template<typename T, typename UIFunction>
    static void DrawComponent(const std::string& name, Entity entity, UIFunction uiFunction)
    {
        // Canonical key for PrefabComponent lookups (e.g. "TransformComponent")
        const std::string componentKey = GetCanonicalComponentName<T>();

        const ImGuiTreeNodeFlags treeNodeFlags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding;
        if (entity.HasComponent<T>())
        {
            ImGui::PushID(componentKey.c_str());

            auto& component = entity.GetComponent<T>();
            const ImVec2 contentRegionAvailable = ImGui::GetContentRegionAvail();

            // Check if this component is overridden on a prefab instance
            bool isPrefabOverride = false;
            bool isPrefabAdded = false;
            if (entity.HasComponent<PrefabComponent>())
            {
                const auto& pc = entity.GetComponent<PrefabComponent>();
                if (pc.IsValid())
                {
                    isPrefabOverride = pc.IsComponentOverridden(componentKey);
                    isPrefabAdded = pc.IsComponentAdded(componentKey);
                }
            }

            // Override visual: bold orange bar on the left for overridden components
            if (isPrefabOverride)
            {
                ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.6f, 0.4f, 0.1f, 0.7f));
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.7f, 0.5f, 0.15f, 0.8f));
            }
            else if (isPrefabAdded)
            {
                ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.1f, 0.5f, 0.1f, 0.7f));
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.15f, 0.6f, 0.15f, 0.8f));
            }
            else
            {
                // No additional handling required.
            }

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{ 4, 4 });
            const f32 lineHeight = ImGui::GetFontSize() + (::GImGui->Style.FramePadding.y * 2.0f);
            ImGui::Separator();

            // Build display name with override indicator
            std::string displayName = name;
            if (isPrefabOverride)
                displayName = "* " + name + " (Override)";
            else if (isPrefabAdded)
                displayName = "+ " + name + " (Added)";
            else
            { /* No additional handling required. */
            }

            const bool open = ImGui::TreeNodeEx(reinterpret_cast<void*>(typeid(T).hash_code()), treeNodeFlags, displayName.c_str());
            ImGui::PopStyleVar();

            if (isPrefabOverride || isPrefabAdded)
            {
                ImGui::PopStyleColor(2);
            }

            ImGui::SameLine(contentRegionAvailable.x - (lineHeight * 0.5f));
            if (ImGui::Button("+", ImVec2{ lineHeight, lineHeight }))
            {
                ImGui::OpenPopup("ComponentSettings");
            }

            bool removeComponent = false;
            if (ImGui::BeginPopup("ComponentSettings"))
            {
                if (ImGui::MenuItem("Remove component"))
                {
                    removeComponent = true;
                }

                // Prefab override context menu items
                if (entity.HasComponent<PrefabComponent>())
                {
                    const auto& pc = entity.GetComponent<PrefabComponent>();
                    if (pc.IsValid())
                    {
                        ImGui::Separator();

                        if (isPrefabOverride || isPrefabAdded)
                        {
                            if (ImGui::MenuItem("Revert to Prefab"))
                            {
                                if (s_DrawComponentScene)
                                {
                                    s_DrawComponentScene->RevertPrefabComponent(entity, componentKey);
                                }
                            }
                            if (ImGui::MenuItem("Apply to Prefab"))
                            {
                                if (s_DrawComponentScene)
                                {
                                    s_DrawComponentScene->ApplyPrefabComponent(entity, componentKey);
                                }
                            }
                        }
                        else
                        {
                            if (ImGui::MenuItem("Mark as Override"))
                            {
                                if (s_DrawComponentScene)
                                {
                                    s_DrawComponentScene->MarkPrefabComponentOverridden(entity, componentKey);
                                }
                            }
                        }
                    }
                }

                ImGui::EndPopup();
            }

            ImGui::PopID();

            if (open)
            {
                // ── Component-level undo tracking ──
                if (s_DrawComponentCmdHistory && s_DrawComponentScene)
                {
                    constexpr bool kByteDetection = std::is_trivially_copyable_v<T> && !PreferValueComparison<T>::value;
                    if constexpr (!kByteDetection && !std::equality_comparable<T>)
                    {
                        // Types without comparison support: no undo tracking
                        uiFunction(component);
                    }
                    else
                    {
                        using Tracker = ComponentEditTracker<T, kByteDetection ? ComponentEditDetection::Bytes : ComponentEditDetection::Value>;
                        static std::unordered_map<u64, Tracker> s_EditStates;
                        // Register this instantiation's map for bulk clearing exactly once. A
                        // capture-less lambda can name an enclosing function's static directly
                        // (statics are not captured), so it converts to the plain function
                        // pointer the registry holds. See DrawComponentSnapshotClearers (#839).
                        [[maybe_unused]] static const bool s_ClearerRegistered = []
                        {
                            DrawComponentSnapshotClearers().push_back([]
                                                                      { s_EditStates.clear(); });
                            return true;
                        }();
                        auto& tracker = s_EditStates[static_cast<u64>(entity.GetUUID()) ^ typeid(T).hash_code()];

                        tracker.BeginFrame(component);
                        uiFunction(component);
                        const bool editFinished = tracker.EndFrame(component, ::GImGui->ActiveId != 0);

                        // Prefab-aware undo push
                        bool pushedAsOverride = false;
                        if (editFinished && entity.HasComponent<PrefabComponent>())
                        {
                            auto& pc = entity.GetComponent<PrefabComponent>();
                            if (pc.IsValid() && !pc.IsComponentOverridden(componentKey))
                            {
                                PrefabComponent pcBefore = pc;
                                pc.MarkComponentOverridden(componentKey);

                                auto compound = std::make_unique<CompoundCommand>("Property Change");
                                compound->Add(std::make_unique<ComponentChangeCommand<T>>(
                                    s_DrawComponentScene, entity.GetUUID(),
                                    tracker.Snapshot(), component, "Property Change"));
                                compound->Add(std::make_unique<ComponentChangeCommand<PrefabComponent>>(
                                    s_DrawComponentScene, entity.GetUUID(),
                                    pcBefore, pc, "Mark Override"));
                                s_DrawComponentCmdHistory->PushAlreadyExecuted(std::move(compound));
                                pushedAsOverride = true;
                            }
                        }
                        if (editFinished && !pushedAsOverride)
                        {
                            s_DrawComponentCmdHistory->PushAlreadyExecuted(
                                std::make_unique<ComponentChangeCommand<T>>(
                                    s_DrawComponentScene, entity.GetUUID(),
                                    tracker.Snapshot(), component, "Property Change"));
                        }
                    }
                }
                else
                {
                    uiFunction(component);
                }

                ImGui::TreePop();
            }

            if (removeComponent)
            {
                if (s_DrawComponentCmdHistory && s_DrawComponentScene)
                {
                    s_DrawComponentCmdHistory->Execute(std::make_unique<RemoveComponentCommand<T>>(
                        s_DrawComponentScene, entity.GetUUID(), entity.GetComponent<T>()));
                }
                else
                {
                    entity.RemoveComponent<T>();
                }
            }
        }
    }

    static void DrawParticleEmissionSection(ParticleEmitter& emitter)
    {
        OLO_PROFILE_FUNCTION();

        if (!ImGui::CollapsingHeader("Emission", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        ImGui::DragFloat("Rate Over Time", &emitter.RateOverTime, 0.5f, 0.0f, 10000.0f);
        ImGui::DragFloat("Initial Speed", &emitter.InitialSpeed, 0.1f, 0.0f, 100.0f);
        ImGui::DragFloat("Speed Variance", &emitter.SpeedVariance, 0.1f, 0.0f, 50.0f);
        ImGui::DragFloat("Lifetime Min", &emitter.LifetimeMin, 0.05f, 0.01f, 100.0f);
        ImGui::DragFloat("Lifetime Max", &emitter.LifetimeMax, 0.05f, 0.01f, 100.0f);
        if (emitter.LifetimeMin > emitter.LifetimeMax)
            std::swap(emitter.LifetimeMin, emitter.LifetimeMax);
        ImGui::DragFloat("Initial Size", &emitter.InitialSize, 0.01f, 0.001f, 50.0f);
        ImGui::DragFloat("Size Variance", &emitter.SizeVariance, 0.01f, 0.0f, 25.0f);
        ImGui::DragFloat("Initial Rotation", &emitter.InitialRotation, 1.0f, -360.0f, 360.0f);
        ImGui::DragFloat("Rotation Variance", &emitter.RotationVariance, 1.0f, 0.0f, 360.0f);
        ImGui::ColorEdit4("Initial Color", glm::value_ptr(emitter.InitialColor));

        const char* shapeItems[] = { "Point", "Sphere", "Box", "Cone", "Ring", "Edge", "Mesh" };
        if (int shapeIdx = std::to_underlying(GetEmissionShapeType(emitter.Shape)); ImGui::Combo("Emission Shape", &shapeIdx, shapeItems, 7))
        {
            switch (static_cast<EmissionShapeType>(shapeIdx))
            {
                case EmissionShapeType::Point:
                    emitter.Shape = EmitPoint{};
                    break;
                case EmissionShapeType::Sphere:
                    emitter.Shape = EmitSphere{};
                    break;
                case EmissionShapeType::Box:
                    emitter.Shape = EmitBox{};
                    break;
                case EmissionShapeType::Cone:
                    emitter.Shape = EmitCone{};
                    break;
                case EmissionShapeType::Ring:
                    emitter.Shape = EmitRing{};
                    break;
                case EmissionShapeType::Edge:
                    emitter.Shape = EmitEdge{};
                    break;
                case EmissionShapeType::Mesh:
                {
                    EmitMesh m;
                    BuildEmitMeshFromPrimitive(m, 0);
                    emitter.Shape = std::move(m);
                    break;
                }
                default:
                    break;
            }
        }
        // Shape-specific parameters
        if (auto* sphere = std::get_if<EmitSphere>(&emitter.Shape))
            ImGui::DragFloat("Sphere Radius", &sphere->Radius, 0.1f, 0.0f, 100.0f);
        if (auto* box = std::get_if<EmitBox>(&emitter.Shape))
            ImGui::DragFloat3("Box Half Extents", glm::value_ptr(box->HalfExtents), 0.1f, 0.0f, 100.0f);
        if (auto* cone = std::get_if<EmitCone>(&emitter.Shape))
        {
            ImGui::DragFloat("Cone Angle", &cone->Angle, 1.0f, 0.0f, 90.0f);
            ImGui::DragFloat("Cone Radius", &cone->Radius, 0.1f, 0.0f, 100.0f);
        }
        if (auto* ring = std::get_if<EmitRing>(&emitter.Shape))
        {
            ImGui::DragFloat("Inner Radius", &ring->InnerRadius, 0.1f, 0.0f, 100.0f);
            ImGui::DragFloat("Outer Radius", &ring->OuterRadius, 0.1f, 0.0f, 100.0f);
            if (ring->InnerRadius > ring->OuterRadius)
                std::swap(ring->InnerRadius, ring->OuterRadius);
        }
        if (auto* edge = std::get_if<EmitEdge>(&emitter.Shape))
            ImGui::DragFloat("Edge Length", &edge->Length, 0.1f, 0.0f, 100.0f);
        if (auto* mesh = std::get_if<EmitMesh>(&emitter.Shape))
        {
            if (int primIdx = mesh->PrimitiveType; ImGui::Combo("Mesh Primitive", &primIdx, EmitMeshPrimitiveNames, EmitMeshPrimitiveCount))
            {
                BuildEmitMeshFromPrimitive(*mesh, primIdx);
            }
            ImGui::Text("Triangles: %u", static_cast<u32>(mesh->Triangles.Num()));
        }
    }

    static void DrawParticleRenderingSection(ParticleSystemComponent& component, ParticleSystem& sys)
    {
        OLO_PROFILE_FUNCTION();

        if (!ImGui::CollapsingHeader("Rendering"))
            return;

        // Blend mode
        const char* blendModes[] = { "Alpha", "Additive", "Premultiplied Alpha" };
        if (int blendIdx = static_cast<int>(std::to_underlying(sys.BlendMode)); ImGui::Combo("Blend Mode", &blendIdx, blendModes, 3))
            sys.BlendMode = static_cast<ParticleBlendMode>(blendIdx);

        // Render mode
        const char* renderModes[] = { "Billboard", "Stretched Billboard", "Mesh" };
        if (int renderIdx = static_cast<int>(std::to_underlying(sys.RenderMode)); ImGui::Combo("Render Mode", &renderIdx, renderModes, 3))
            sys.RenderMode = static_cast<ParticleRenderMode>(renderIdx);

        ImGui::Checkbox("Depth Sort", &sys.DepthSortEnabled);

        // GPU compute simulation
        ImGui::Checkbox("GPU Simulation", &sys.UseGPU);
        if (sys.UseGPU)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(Billboard only)");
            if (const auto* gpu = sys.GetGPUSystem())
            {
                ImGui::Text("GPU Alive: %u", gpu->GetAliveCount());
            }
        }

        ImGui::DragFloat("Velocity Inheritance", &sys.VelocityInheritance, 0.01f, 0.0f, 1.0f);

        // Soft particles
        ImGui::Checkbox("Soft Particles", &sys.SoftParticlesEnabled);
        if (sys.SoftParticlesEnabled)
        {
            ImGui::DragFloat("Soft Distance", &sys.SoftParticleDistance, 0.1f, 0.01f, 50.0f);
        }

        ImGui::Button("Texture", ImVec2(100.0f, 0.0f));
        if (ImGui::BeginDragDropTarget())
        {
            if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
            {
                std::filesystem::path texturePath = PathFromUtf8Payload(*payload);
                // Particle sprites are authored colour content.
                Ref<Texture2D> const texture = Texture2D::Create(texturePath.string(), /*srgb=*/true);
                if (texture && texture->IsLoaded())
                {
                    component.Texture = texture;
                }
                else
                {
                    OLO_WARN("Could not load texture {0}", texturePath.filename().string());
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (component.Texture)
        {
            ImGui::SameLine();
            ImGui::Text("%s", "Loaded");
            ImGui::SameLine();
            if (ImGui::Button("Clear Texture"))
                component.Texture = nullptr;
        }

        // Mesh selection (shown when render mode is Mesh)
        if (sys.RenderMode == ParticleRenderMode::Mesh)
        {
            ImGui::Text("Particle Mesh: %s", component.ParticleMesh ? "Assigned" : "None");
            ImGui::Button("Assign Mesh", ImVec2(100.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_MODEL"))
                {
                    std::filesystem::path meshPath = PathFromUtf8Payload(*payload);
                    auto model = Ref<Model>::Create(meshPath.string());
                    if (model && model->GetMeshCount() > 0)
                    {
                        auto meshSource = model->CreateCombinedMeshSource();
                        if (meshSource)
                            component.ParticleMesh = Ref<Mesh>::Create(meshSource);
                    }
                    else
                    {
                        OLO_WARN("Could not load mesh {0}", meshPath.filename().string());
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.ParticleMesh)
            {
                ImGui::SameLine();
                if (ImGui::Button("Clear Mesh"))
                    component.ParticleMesh = nullptr;
            }
        }
    }

    void SceneHierarchyPanel::DrawEntityReferenceField(const char* label, const char* idSuffix, UUID& targetEntity)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Context)
        {
            return;
        }

        ImGui::Text("%s:", label);
        ImGui::SameLine();

        // Resolve the current reference to a friendly display name.
        std::string current;
        if (static_cast<u64>(targetEntity) != 0)
        {
            if (auto ent = m_Context->TryGetEntityWithUUID(targetEntity); ent && ent->HasComponent<TagComponent>())
            {
                current = ent->GetComponent<TagComponent>().Tag;
            }
            else if (ent)
            {
                current = "Entity";
            }
            else
            {
                current = "(missing)";
            }
        }
        else
        {
            current = "(none)";
        }

        const std::string popupId = std::string("##EntityPicker_") + idSuffix;
        if (ImGui::Button((current + "##pick_" + idSuffix).c_str()))
        {
            ImGui::OpenPopup(popupId.c_str());
        }

        // Fallback: still accept an entity dragged from the hierarchy (works when
        // the Properties panel stays on this entity, e.g. a single-entity scene).
        if (ImGui::BeginDragDropTarget())
        {
            if (auto const* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
            {
                if (payload->Data && payload->DataSize >= static_cast<int>(sizeof(UUID)))
                {
                    targetEntity = *static_cast<const UUID*>(payload->Data);
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (static_cast<u64>(targetEntity) != 0)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton((std::string("Clear##") + idSuffix).c_str()))
            {
                targetEntity = 0;
            }
        }

        if (ImGui::BeginPopup(popupId.c_str()))
        {
            // Shared across IK fields — only one picker popup is open at a time.
            static ImGuiTextFilter filter;
            if (ImGui::IsWindowAppearing())
            {
                filter.Clear();
                ImGui::SetKeyboardFocusHere();
            }
            filter.Draw("##entityfilter", 200.0f);
            ImGui::Separator();

            if (ImGui::Selectable("(none)", static_cast<u64>(targetEntity) == 0))
            {
                targetEntity = 0;
                ImGui::CloseCurrentPopup();
            }

            m_Context->m_Registry.view<entt::entity>().each([&](auto e)
                                                            {
                Entity ent{ e, *m_Context };
                if (!ent.HasComponent<TagComponent>())
                {
                    return;
                }
                const std::string& tag = ent.GetComponent<TagComponent>().Tag;
                if (!filter.PassFilter(tag.c_str()))
                {
                    return;
                }
                auto id = static_cast<u64>(ent.GetUUID());
                std::string row = tag + "##ent_" + std::to_string(id);
                if (ImGui::Selectable(row.c_str(), static_cast<u64>(targetEntity) == id))
                {
                    targetEntity = ent.GetUUID();
                    ImGui::CloseCurrentPopup();
                } });

            ImGui::EndPopup();
        }
    }

    void SceneHierarchyPanel::DrawComponents(Entity entity)
    {
        // Set file-scope state for DrawComponent undo integration, and drop it again on
        // the way out — the Ref<Scene> must not outlive this call (see the declaration).
        const DrawComponentStateScope drawComponentState(m_CommandHistory, m_Context);

        if (entity.HasComponent<TagComponent>())
        {
            auto& tag = entity.GetComponent<TagComponent>().Tag;

            char buffer[256];
            ::memset(buffer, 0, sizeof(buffer));
            std::strncpy(buffer, tag.c_str(), sizeof(buffer) - 1);

            // Save tag before InputText modifies it (for undo tracking)
            static std::string s_TagEditStart;
            const std::string tagBeforeInput = tag;

            if (ImGui::InputText("##Tag", buffer, sizeof(buffer)))
            {
                std::string oldTag = tag;
                tag = std::string(buffer);
                m_Context->UpdateEntityName(entity, oldTag, tag);
            }

            if (ImGui::IsItemActivated())
            {
                s_TagEditStart = tagBeforeInput;
            }

            if (ImGui::IsItemDeactivatedAfterEdit() && m_CommandHistory)
            {
                m_CommandHistory->PushAlreadyExecuted(
                    std::make_unique<RenameEntityCommand>(m_Context, entity.GetUUID(), s_TagEditStart, tag));
            }
        }

        ImGui::SameLine();
        ImGui::PushItemWidth(-1);

        if (ImGui::Button("Add Component"))
        {
            ImGui::OpenPopup("AddComponent");
        }

        if (ImGui::BeginPopup("AddComponent"))
        {
            DisplayAddComponentEntry<CameraComponent>("Camera");
            DisplayAddComponentEntry<ScriptComponent>("Script");
            DisplayAddComponentEntry<LuaScriptComponent>("Lua Script");
            DisplayAddComponentEntry<SpriteRendererComponent>("Sprite Renderer");
            DisplayAddComponentEntry<CircleRendererComponent>("Circle Renderer");
            DisplayAddComponentEntry<TilemapComponent>("Tilemap");
            DisplayAddComponentEntry<Rigidbody2DComponent>("Rigidbody 2D");
            DisplayAddComponentEntry<BoxCollider2DComponent>("Box Collider 2D");
            DisplayAddComponentEntry<CircleCollider2DComponent>("Circle Collider 2D");
            DisplayAddComponentEntry<TextComponent>("Text Component");
            DisplayAddComponentEntry<LocalizedTextComponent>("Localized Text");

            ImGui::Separator();

            // 3D Components
            DisplayAddComponentEntry<MeshComponent>("Mesh");
            DisplayAddComponentEntry<InstancedMeshComponent>("Instanced Mesh");
            DisplayAddComponentEntry<ModelComponent>("Model (with Materials)");
            DisplayAddComponentEntry<MaterialComponent>("Material");
            DisplayAddComponentEntry<MaterialOverridesComponent>("Material Overrides");
            DisplayAddComponentEntry<LODGroupComponent>("LOD Group");
            DisplayAddComponentEntry<TileRendererComponent>("Tile Renderer");
            DisplayAddComponentEntry<DirectionalLightComponent>("Directional Light");
            DisplayAddComponentEntry<PointLightComponent>("Point Light");
            DisplayAddComponentEntry<SpotLightComponent>("Spot Light");
            DisplayAddComponentEntry<SphereAreaLightComponent>("Sphere Area Light");
            DisplayAddComponentEntry<EnvironmentMapComponent>("Environment Map (Skybox/IBL)");
            DisplayAddComponentEntry<ProceduralSkyComponent>("Procedural Sky");
            DisplayAddComponentEntry<StarNestSkyComponent>("Star Nest Sky (Nebula)");
            DisplayAddComponentEntry<TimeOfDayComponent>("Time Of Day");
            DisplayAddComponentEntry<WeatherStateComponent>("Weather Director");
            DisplayAddComponentEntry<CloudscapeComponent>("Volumetric Cloudscape");

            ImGui::Separator();

            // 3D Physics Components
            DisplayAddComponentEntry<Rigidbody3DComponent>("Rigidbody 3D");
            DisplayAddComponentEntry<BoxCollider3DComponent>("Box Collider 3D");
            DisplayAddComponentEntry<SphereCollider3DComponent>("Sphere Collider 3D");
            DisplayAddComponentEntry<CapsuleCollider3DComponent>("Capsule Collider 3D");
            DisplayAddComponentEntry<MeshCollider3DComponent>("Mesh Collider 3D");
            DisplayAddComponentEntry<ConvexMeshCollider3DComponent>("Convex Mesh Collider 3D");
            DisplayAddComponentEntry<TriangleMeshCollider3DComponent>("Triangle Mesh Collider 3D");
            DisplayAddComponentEntry<CharacterController3DComponent>("Character Controller 3D");
            DisplayAddComponentEntry<PhysicsJoint3DComponent>("Physics Joint 3D");
            DisplayAddComponentEntry<RagdollComponent>("Ragdoll");
            DisplayAddComponentEntry<ClothComponent>("Cloth");
            // Force-model vehicles (issue #438). Both need a dynamic Rigidbody 3D;
            // Boat additionally wants a Buoyancy component and a Water surface.
            DisplayAddComponentEntry<BoatComponent>("Boat");
            DisplayAddComponentEntry<SailComponent>("Sail");
            DisplayAddComponentEntry<AircraftComponent>("Aircraft");

            // Discovery loop (issue #881).
            DisplayAddComponentEntry<DiscoverableComponent>("Discoverable");
            DisplayAddComponentEntry<DiscoveredSetComponent>("Discovered Set");

            // Destruction (issues #459 / #786). Destructible turns an object into
            // debris on damage; Structural Node makes a set of destructibles hold
            // each other up, so removing one brings down what it was carrying.
            DisplayAddComponentEntry<DestructibleComponent>("Destructible");
            DisplayAddComponentEntry<StructuralNodeComponent>("Structural Node");

            ImGui::Separator();

            // Audio Components
            DisplayAddComponentEntry<AudioSourceComponent>("Audio Source");
            DisplayAddComponentEntry<AudioListenerComponent>("Audio Listener");
            DisplayAddComponentEntry<AudioSoundGraphComponent>("Audio Sound Graph");

            // Video Components
            DisplayAddComponentEntry<VideoOverlayComponent>("Video Overlay");
            DisplayAddComponentEntry<VideoSurfaceComponent>("Video Surface");

            ImGui::Separator();

            // Particle System
            DisplayAddComponentEntry<ParticleSystemComponent>("Particle System");

            if (!m_SelectionContext.HasComponent<ParticleSystemComponent>())
            {
                auto applyParticlePreset = [this](const char* label, void (*applyFn)(ParticleSystem&))
                {
                    if (ImGui::MenuItem(label))
                    {
                        if (m_CommandHistory)
                        {
                            m_CommandHistory->Execute(
                                std::make_unique<AddComponentWithInitCommand<ParticleSystemComponent>>(
                                    m_Context, m_SelectionContext.GetUUID(),
                                    [applyFn](ParticleSystemComponent& comp)
                                    { applyFn(comp.System); },
                                    std::string("Add ") + label));
                        }
                        else
                        {
                            auto& comp = m_SelectionContext.AddComponent<ParticleSystemComponent>();
                            applyFn(comp.System);
                        }
                        ImGui::CloseCurrentPopup();
                    }
                };

                applyParticlePreset("Snowfall Particle System", ParticlePresets::ApplySnowfall);
                applyParticlePreset("Blizzard Particle System", ParticlePresets::ApplyBlizzard);
                applyParticlePreset("Smoke Particle System", ParticlePresets::ApplySmoke);
                applyParticlePreset("Thick Smoke Particle System", ParticlePresets::ApplyThickSmoke);
                applyParticlePreset("Light Smoke Particle System", ParticlePresets::ApplyLightSmoke);
            }

            ImGui::Separator();

            // Terrain
            DisplayAddComponentEntry<TerrainComponent>("Terrain");
            DisplayAddComponentEntry<FoliageComponent>("Foliage");
            DisplayAddComponentEntry<SnowDeformerComponent>("Snow Deformer");
            DisplayAddComponentEntry<FoliageInteractionComponent>("Foliage Interaction");
            DisplayAddComponentEntry<VirtualMeshComponent>("Virtual Mesh");
            DisplayAddComponentEntry<GroomComponent>("Groom");
            DisplayAddComponentEntry<GroomSoftIntersectionComponent>("Groom Soft Intersections");
            DisplayAddComponentEntry<GroomWetnessComponent>("Groom Wetness");
            DisplayAddComponentEntry<GroomBindingComponent>("Groom Binding");
            DisplayAddComponentEntry<GroomFibreComponent>("Groom Fibre Material");
            DisplayAddComponentEntry<GroomCoatShadowComponent>("Groom Coat Shadow");
            DisplayAddComponentEntry<GroomLodComponent>("Groom LOD");
            DisplayAddComponentEntry<AnimalBudgetComponent>("Animal Budget");
            DisplayAddComponentEntry<CrowdAnimationComponent>("Crowd Animation");
            DisplayAddComponentEntry<AnimalPathComponent>("Animal Path");
            DisplayAddComponentEntry<GroomSceneShadowComponent>("Groom Scene Shadow");
            DisplayAddComponentEntry<GroomCoatComponent>("Groom Coat");
            DisplayAddComponentEntry<GroomSimulationComponent>("Groom Simulation");
            DisplayAddComponentEntry<GroomColliderComponent>("Groom Collider");
            DisplayAddComponentEntry<FogVolumeComponent>("Fog Volume");
            DisplayAddComponentEntry<DecalComponent>("Decal");
            DisplayAddComponentEntry<WaterComponent>("Water");
            DisplayAddComponentEntry<BuoyancyComponent>("Buoyancy");
            DisplayAddComponentEntry<FluidComponent>("Fluid");
            DisplayAddComponentEntry<FluidEmitterComponent>("Fluid Emitter");
            DisplayAddComponentEntry<FluidKillVolumeComponent>("Fluid Kill Volume");

            ImGui::Separator();

            // Animation Components
            DisplayAddComponentEntry<AnimationStateComponent>("Animation State");
            DisplayAddComponentEntry<AnimationGraphComponent>("Animation Graph");
            DisplayAddComponentEntry<SkeletonComponent>("Skeleton");
            DisplayAddComponentEntry<BoneAttachmentComponent>("Bone Attachment");
            DisplayAddComponentEntry<PickVolumesComponent>("Pick Volumes");
            DisplayAddComponentEntry<MorphTargetComponent>("Morph Targets");
            DisplayAddComponentEntry<CinematicComponent>("Cinematic Sequence");

            ImGui::Separator();

            // UI Components
            DisplayAddComponentEntry<UICanvasComponent>("UI Canvas");
            DisplayAddComponentEntry<UIRectTransformComponent>("UI Rect Transform");
            DisplayAddComponentEntry<UIPanelComponent>("UI Panel");
            DisplayAddComponentEntry<UIImageComponent>("UI Image");
            DisplayAddComponentEntry<UITextComponent>("UI Text");
            DisplayAddComponentEntry<DiscoveryObjectiveMarkerComponent>("Discovery Objective Marker");
            DisplayAddComponentEntry<DiscoveryReadoutComponent>("Discovery Readout");
            DisplayAddComponentEntry<UIButtonComponent>("UI Button");
            DisplayAddComponentEntry<UISliderComponent>("UI Slider");
            DisplayAddComponentEntry<UICheckboxComponent>("UI Checkbox");
            DisplayAddComponentEntry<UIProgressBarComponent>("UI Progress Bar");
            DisplayAddComponentEntry<UIInputFieldComponent>("UI Input Field");
            DisplayAddComponentEntry<UIDataComponent>("UI Data");
            DisplayAddComponentEntry<UIScrollViewComponent>("UI Scroll View");
            DisplayAddComponentEntry<UIDropdownComponent>("UI Dropdown");
            DisplayAddComponentEntry<UIGridLayoutComponent>("UI Grid Layout");
            DisplayAddComponentEntry<UIToggleComponent>("UI Toggle");
            DisplayAddComponentEntry<LightProbeComponent>("Light Probe");
            DisplayAddComponentEntry<LightProbeVolumeComponent>("Light Probe Volume");
            DisplayAddComponentEntry<ReflectionProbeComponent>("Reflection Probe");
            DisplayAddComponentEntry<StreamingVolumeComponent>("Streaming Volume");

            ImGui::Separator();

            // Networking
            DisplayAddComponentEntry<NetworkIdentityComponent>("Network Identity");

            ImGui::Separator();

            // Dialogue
            DisplayAddComponentEntry<DialogueComponent>("Dialogue");
            DisplayAddComponentEntry<VisualScriptComponent>("Visual Script");

            ImGui::Separator();

            // Navigation
            DisplayAddComponentEntry<NavMeshBoundsComponent>("NavMesh Bounds");
            DisplayAddComponentEntry<NavAgentComponent>("Nav Agent");

            ImGui::Separator();

            // AI
            DisplayAddComponentEntry<BehaviorTreeComponent>("Behavior Tree");
            DisplayAddComponentEntry<StateMachineComponent>("State Machine");
            DisplayAddComponentEntry<GoapAgentComponent>("GOAP Agent");
            DisplayAddComponentEntry<PerceptionComponent>("Perception");
            DisplayAddComponentEntry<PerceptibleComponent>("Perceptible");
            DisplayAddComponentEntry<BoidComponent>("Boid (Flocking)");
            DisplayAddComponentEntry<BoidObstacleComponent>("Boid Obstacle");

            ImGui::Separator();

            // Player + camera rig (issue #645). PlayerRig goes on the character
            // (next to CharacterController3D); CameraRig goes on the camera and
            // points back at it. First person is a zero-length boom.
            DisplayAddComponentEntry<PlayerRigComponent>("Player Rig");
            DisplayAddComponentEntry<CameraRigComponent>("Camera Rig (Spring Arm)");

            ImGui::Separator();

            // Inventory
            DisplayAddComponentEntry<InventoryComponent>("Inventory");
            DisplayAddComponentEntry<ItemPickupComponent>("Item Pickup");
            DisplayAddComponentEntry<ItemContainerComponent>("Item Container");

            ImGui::Separator();

            // Quest
            DisplayAddComponentEntry<QuestJournalComponent>("Quest Journal");
            DisplayAddComponentEntry<QuestGiverComponent>("Quest Giver");

            ImGui::Separator();

            // Gameplay Ability System
            DisplayAddComponentEntry<AbilityComponent>("Gameplay Ability");
            DisplayAddComponentEntry<ProgressionComponent>("Progression");

            ImGui::Separator();

            // Animation IK
            DisplayAddComponentEntry<IKTargetComponent>("IK Target");
            DisplayAddComponentEntry<SpringBoneComponent>("Spring Bones");
            DisplayAddComponentEntry<NoiseAnimationComponent>("Noise Animator");
            DisplayAddComponentEntry<RetargetingComponent>("Animation Retargeting");
            DisplayAddComponentEntry<FootIKComponent>("Foot IK (Ground Adaptation)");
            DisplayAddComponentEntry<LocomotionComponent>("Locomotion Controller");

            // The open project's native game module (issue #1731): its components
            // are registered at run time, so they are listed from its registry.
            if (GameModuleInspector::DrawAddComponentEntries(m_SelectionContext, m_Context, m_CommandHistory))
                ImGui::CloseCurrentPopup();

            ImGui::EndPopup();
        }

        ImGui::PopItemWidth();

        DrawComponent<TransformComponent>("Transform", entity, [](auto& component)
                                          {
            DrawVec3Control("Translation", component.Translation);
            glm::vec3 rotation = glm::degrees(component.GetRotationEuler());
            glm::vec3 savedRotation = rotation;
            DrawVec3Control("Rotation", rotation);
            // Bit-exact edit detection — DragFloat3 returns the input bytes
            // verbatim when the user doesn't interact, so any byte difference
            // is a real user edit (cpp-coding-quality §2a; an epsilon compare
            // here would mask sub-degree edits the user actually intended).
            if (std::memcmp(&rotation, &savedRotation, sizeof(glm::vec3)) != 0)
            {
                component.SetRotationEuler(glm::radians(rotation));
            }
            DrawVec3Control("Scale", component.Scale, 1.0f); });

        // Bone attachment (issue #1533). The Transform above is an offset in the
        // bone's model-space frame while this resolves; the status row says what
        // the renderer is actually doing, because a fallback to parent-relative
        // composition looks like a plausible pose, not like an error.
        DrawComponent<BoneAttachmentComponent>("Bone Attachment", entity, [entity, scene = m_Context](auto& component) mutable
                                               {
            ImGui::Checkbox("Enabled##BoneAttachment", &component.m_Enabled);

            // The bone list is the PARENT's skeleton: the one the attachment
            // composes against, not this entity's.
            const Skeleton* skeleton = nullptr;
            if (Entity parent = entity.GetParent(); parent && parent.HasComponent<SkeletonComponent>())
            {
                skeleton = parent.GetComponent<SkeletonComponent>().m_Skeleton.Raw();
            }

            const char* preview = component.m_BoneName.empty() ? "<none>" : component.m_BoneName.c_str();
            if (ImGui::BeginCombo("Bone##BoneAttachment", preview))
            {
                if (skeleton == nullptr || skeleton->m_BoneNames.empty())
                {
                    ImGui::TextDisabled("The parent entity has no skeleton to pick a bone from.");
                }
                else
                {
                    for (const std::string& boneName : skeleton->m_BoneNames)
                    {
                        if (ImGui::Selectable(boneName.c_str(), boneName == component.m_BoneName))
                        {
                            component.m_BoneName = boneName;
                        }
                    }
                }
                ImGui::EndCombo();
            }

            // Free text as well: a name can be authored before the skeleton it
            // names has loaded, and a scene file may carry one it does not have.
            char boneBuffer[256];
            ::memset(boneBuffer, 0, sizeof(boneBuffer));
            std::strncpy(boneBuffer, component.m_BoneName.c_str(), sizeof(boneBuffer) - 1);
            if (ImGui::InputText("Bone Name##BoneAttachment", boneBuffer, sizeof(boneBuffer)))
            {
                component.m_BoneName = std::string(boneBuffer);
            }

            if (!scene)
            {
                return;
            }
            if (const auto resolution = scene->ResolveBoneAttachment(static_cast<entt::entity>(entity)); resolution)
            {
                if (resolution->Status == BoneAttachmentStatus::Attached)
                {
                    ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "Following bone '%s' (index %d).",
                                       component.m_BoneName.c_str(), resolution->BoneIndex);
                }
                else
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Not following a bone: %s.",
                                       DescribeBoneAttachmentStatus(resolution->Status));
                    ImGui::TextDisabled("Composing parent-relative instead (%s).",
                                        BoneAttachmentStatusToString(resolution->Status));
                }
            } });

        DrawComponent<CameraComponent>("Camera", entity, [](auto& component)
                                       {
            auto& camera = component.Camera;

            ImGui::Checkbox("Primary", &component.Primary);

            const char* const projectionTypeStrings[2] = { "Perspective", "Orthographic" };
            if (const char* currentProjectionTypeString = projectionTypeStrings[static_cast<int>(camera.GetProjectionType())]; ImGui::BeginCombo("Projection", currentProjectionTypeString))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const bool isSelected = currentProjectionTypeString == projectionTypeStrings[i];
                    if (ImGui::Selectable(projectionTypeStrings[i], isSelected))
                    {
                        currentProjectionTypeString = projectionTypeStrings[i];
                        camera.SetProjectionType(static_cast<SceneCamera::ProjectionType>(i));
                    }

                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }

            if (camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective)
            {
                if (f32 perspectiveVerticalFov = glm::degrees(camera.GetPerspectiveVerticalFOV()); ImGui::DragFloat("Vertical FOV", &perspectiveVerticalFov))
                {
                    camera.SetPerspectiveVerticalFOV(glm::radians(perspectiveVerticalFov));
                }

                if (f32 perspectiveNear = camera.GetPerspectiveNearClip(); ImGui::DragFloat("Near", &perspectiveNear))
                {
                    camera.SetPerspectiveNearClip(perspectiveNear);
                }

                f32 perspectiveFar = camera.GetPerspectiveFarClip();
                if (ImGui::DragFloat("Far", &perspectiveFar))
                {
                    camera.SetPerspectiveFarClip(perspectiveFar);
                }
            }

            if (camera.GetProjectionType() == SceneCamera::ProjectionType::Orthographic)
            {
                if (f32 orthoSize = camera.GetOrthographicSize(); ImGui::DragFloat("Size", &orthoSize))
                {
                    camera.SetOrthographicSize(orthoSize);
                }

                if (f32 orthoNear = camera.GetOrthographicNearClip(); ImGui::DragFloat("Near", &orthoNear))
                {
                    camera.SetOrthographicNearClip(orthoNear);
                }

                if (f32 orthoFar = camera.GetOrthographicFarClip(); ImGui::DragFloat("Far", &orthoFar))
                {
                    camera.SetOrthographicFarClip(orthoFar);
                }

                ImGui::Checkbox("Fixed Aspect Ratio", &component.FixedAspectRatio);
            }

            ImGui::Separator();
            ImGui::Checkbox("Runtime Control (FPS Fly)", &component.RuntimeControl);
            if (component.RuntimeControl)
            {
                ImGui::DragFloat("Fly Speed", &component.FlySpeed, 0.1f, 0.1f, 100.0f);
            } });

        DrawComponent<ScriptComponent>("Script", entity, [entity, scene = m_Context](auto& component) mutable
                                       {
            bool scriptClassExists = ScriptEngine::EntityClassExists(component.ClassName);

            // Dropdown picker from registered script classes
            {
                const auto& entityClasses = ScriptEngine::GetEntityClasses();
                static std::vector<std::string> cachedClassNames;
                std::vector<std::string> currentClassNames;
                currentClassNames.reserve(entityClasses.size());
                for (const auto& [name, _] : entityClasses)
                    currentClassNames.push_back(name);
                std::ranges::sort(currentClassNames);
                if (currentClassNames != cachedClassNames)
                {
                    cachedClassNames = std::move(currentClassNames);
                }

                const char* currentItem = component.ClassName.c_str();
                UI::ScopedStyleColor textColor(ImGuiCol_Text, ImVec4(0.9f, 0.2f, 0.3f, 1.0f), !scriptClassExists);

                if (ImGui::BeginCombo("Class", currentItem))
                {
                    for (const auto& name : cachedClassNames)
                    {
                        bool isSelected = (component.ClassName == name);
                        if (ImGui::Selectable(name.c_str(), isSelected))
                            component.ClassName = name;
                        if (isSelected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            }

            // Fields

            if (bool sceneRunning = scene->IsRunning(); sceneRunning)
            {
                if (Ref<ScriptInstance> scriptInstance = ScriptEngine::GetEntityScriptInstance(entity.GetUUID()); scriptInstance)
                {
                    for (const auto& fields = scriptInstance->GetScriptClass()->GetFields(); const auto& [name, field] : fields)
                    {
                        if (field.Type == ScriptFieldType::Float)
                        {
                            if (f32 data = scriptInstance->GetFieldValue<f32>(name); ImGui::DragFloat(name.c_str(), &data))
                            {
                                scriptInstance->SetFieldValue(name, data);
                            }
                        }
                    }
                }
            }
            else
            {
            if (scriptClassExists)
            {
                Ref<ScriptClass> entityClass = ScriptEngine::GetEntityClass(component.ClassName);
                const auto& fields = entityClass->GetFields();
                auto& entityFields = ScriptEngine::GetScriptFieldMap(entity);
                static std::unordered_map<std::string, f32> s_ScriptFieldSnapshots;
                    for (const auto& [name, field] : fields)
                    {
                        auto const snapshotKey = std::to_string(static_cast<u64>(entity.GetUUID())) + "::" + name;
                        // Field has been set in editor
                        if (entityFields.contains(name))
                        {
                            ScriptFieldInstance& scriptField = entityFields.at(name);

                            if (field.Type == ScriptFieldType::Float)
                            {
                                f32 data = scriptField.GetValue<f32>();
                                f32 preEditValue = data;
                                if (ImGui::DragFloat(name.c_str(), &data))
                                {
                                    scriptField.SetValue(data);
                                }
                                // Track undo for script field edits
                                if (s_DrawComponentCmdHistory && s_DrawComponentScene)
                                {
                                    if (ImGui::IsItemActivated())
                                    {
                                        s_ScriptFieldSnapshots[snapshotKey] = preEditValue;
                                    }
                                    if (ImGui::IsItemDeactivatedAfterEdit())
                                    {
                                        if (auto snapIt = s_ScriptFieldSnapshots.find(snapshotKey); snapIt != s_ScriptFieldSnapshots.end())
                                        {
                                            s_DrawComponentCmdHistory->PushAlreadyExecuted(
                                                std::make_unique<ScriptFieldChangeCommand>(
                                                    s_DrawComponentScene, entity.GetUUID(),
                                                    name, snapIt->second, data));
                                        }
                                    }
                                }
                            }
                        }
                        else
                        {
                            if (field.Type == ScriptFieldType::Float)
                            {
                                f32 data = 0.0f;
                                if (ImGui::DragFloat(name.c_str(), &data))
                                {
                                    ScriptFieldInstance& fieldInstance = entityFields[name];
                                    fieldInstance.Field = field;
                                    fieldInstance.SetValue(data);
                                }
                                // Track undo for newly created script field
                                if (s_DrawComponentCmdHistory && s_DrawComponentScene && ImGui::IsItemDeactivatedAfterEdit())
                                {
                                    s_DrawComponentCmdHistory->PushAlreadyExecuted(
                                        std::make_unique<ScriptFieldChangeCommand>(
                                            s_DrawComponentScene, entity.GetUUID(),
                                            name, 0.0f, data));
                                }
                            }
                        }
                    }
                }
            } });

        DrawComponent<LuaScriptComponent>("Lua Script", entity, [](auto& component)
                                          {
            if (ImGui::InputText("Script File", &component.ScriptFile))
            {
            }
            ImGui::TextDisabled("Relative to project assets directory"); });

        DrawComponent<SpriteRendererComponent>("Sprite Renderer", entity, [](auto& component)
                                               {
            ImGui::ColorEdit4("Color", glm::value_ptr(component.Color));

            ImGui::Button("Texture", ImVec2(100.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
            if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path texturePath = PathFromUtf8Payload(*payload);
                    auto manager = Project::GetAssetManager().As<EditorAssetManager>();
                    const auto texture = manager ? manager->ImportTexture(texturePath, /*srgb=*/true) : nullptr;
                    if (texture && texture->IsLoaded())
                    {
                        component.Texture = texture;
                    }
                    else
                    {
                        OLO_WARN("Could not load texture {0}", texturePath.filename().string());
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::DragFloat("Tiling Factor", &component.TilingFactor, 0.1f, 0.0f, 100.0f); });

        DrawComponent<CircleRendererComponent>("Circle Renderer", entity, [](auto& component)
                                               {
            ImGui::ColorEdit4("Color", glm::value_ptr(component.Color));
            ImGui::DragFloat("Thickness", &component.Thickness, 0.025f, 0.0f, 1.0f);
            ImGui::DragFloat("Fade", &component.Fade, 0.00025f, 0.0f, 1.0f); });

        DrawComponent<TilemapComponent>("Tilemap", entity, [](auto& component)
                                        {
            // Read-only geometry here on purpose: resizing the grid rewrites every
            // layer, so it belongs behind the painter panel's explicit "Apply Size"
            // button rather than on a drag that fires mid-sweep.
            ImGui::Text("Grid: %u x %u tiles", component.Width, component.Height);
            ImGui::Text("Layers: %zu", component.Layers.size());

            std::string tilesetLabel = component.TilesetHandle != 0
                                           ? "Tileset: " + std::to_string(static_cast<u64>(component.TilesetHandle))
                                           : std::string("Tileset: <none>");
            ImGui::Button(tilesetLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle const handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::Tileset)
                        {
                            component.TilesetHandle = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Dropped asset is not a Tileset (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.TilesetHandle != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##Tileset"))
                    component.TilesetHandle = 0;
            }

            ImGui::ColorEdit4("Color", glm::value_ptr(component.Color));
            ImGui::DragFloat("Tile Size", &component.TileSize, 0.01f, 0.0001f, 10000.0f);
            ImGui::Checkbox("Generate Colliders", &component.GenerateColliders);
            ImGui::DragFloat("Collider Friction", &component.ColliderFriction, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Collider Restitution", &component.ColliderRestitution, 0.01f, 0.0f, 1.0f);
            ImGui::TextDisabled("Paint tiles in Window > Tilemap Painter."); });

        DrawComponent<Rigidbody2DComponent>("Rigidbody 2D", entity, [entity](auto& component)
                                            {
            if (component.Type == Rigidbody2DComponent::BodyType::Dynamic && entity.GetScene()->HasSingularParentFrame(entity, true))
                ImGui::TextWrapped("Physics writeback paused: the parent transform is singular. Restore independent parent axes to resume.");
            const char* const bodyTypeStrings[] = { "Static", "Dynamic", "Kinematic" };
            if (const char* currentBodyTypeString = bodyTypeStrings[static_cast<int>(component.Type)]; ImGui::BeginCombo("Body Type", currentBodyTypeString))
            {
                for (int i = 0; i < 3; ++i)
                {
                    const bool isSelected = currentBodyTypeString == bodyTypeStrings[i];
                    if (ImGui::Selectable(bodyTypeStrings[i], isSelected))
                    {
                        currentBodyTypeString = bodyTypeStrings[i];
                        component.Type = static_cast<Rigidbody2DComponent::BodyType>(i);
                    }

                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }

            ImGui::Checkbox("Fixed Rotation", &component.FixedRotation); });

        DrawComponent<BoxCollider2DComponent>("Box Collider 2D", entity, [](auto& component)
                                              {
            ImGui::DragFloat2("Offset", glm::value_ptr(component.Offset));
            ImGui::DragFloat2("Size", glm::value_ptr(component.Size));
            ImGui::DragFloat("Density", &component.Density, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Friction", &component.Friction, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Restitution", &component.Restitution, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Restitution Threshold", &component.RestitutionThreshold, 0.01f, 0.0f); });

        DrawComponent<CircleCollider2DComponent>("Circle Collider 2D", entity, [](auto& component)
                                                 {
            ImGui::DragFloat2("Offset", glm::value_ptr(component.Offset));
            ImGui::DragFloat("Radius", &component.Radius);
            ImGui::DragFloat("Density", &component.Density, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Friction", &component.Friction, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Restitution", &component.Restitution, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Restitution Threshold", &component.RestitutionThreshold, 0.01f, 0.0f); });

        DrawComponent<TextComponent>("Text Renderer", entity, [](auto& component)
                                     {
            ImGui::InputTextMultiline("Text String", &component.TextString);
            ImGui::ColorEdit4("Color", glm::value_ptr(component.Color));
            ImGui::DragFloat("Kerning", &component.Kerning, 0.025f);
            ImGui::DragFloat("Line Spacing", &component.LineSpacing, 0.025f);
            ImGui::DragFloat("Max Width", &component.MaxWidth, 0.1f, 0.0f, 100.0f);
            ImGui::Checkbox("Drop Shadow", &component.DropShadow);
            if (component.DropShadow)
            {
                ImGui::DragFloat("Shadow Distance", &component.ShadowDistance, 0.001f, 0.0f, 1.0f);
                ImGui::ColorEdit4("Shadow Color", glm::value_ptr(component.ShadowColor));
            } });

        DrawComponent<LocalizedTextComponent>("Localized Text", entity, [](auto& component)
                                              {
            // Auto-localizes the entity's TextComponent.TextString. The
            // resolved string + a small "RESOLVED:" preview is shown so the
            // user can verify their key lookup without flipping locales.
            ImGui::InputText("Localization Key", &component.LocalizationKey);
            if (!component.LocalizationKey.empty())
            {
                // Gate Get() on HasKey() to avoid spamming the missing-key
                // accumulator every frame the inspector is open on a key
                // the active locale doesn't have. The inspector is a
                // diagnostic surface — its lookups shouldn't show up in
                // the editor panel's "missing keys at runtime" report.
                ImGui::TextDisabled("Locale: %s", LocalizationManager::GetCurrentLocale().c_str());
                if (LocalizationManager::HasKey(component.LocalizationKey))
                {
                    const std::string resolved = LocalizationManager::Get(component.LocalizationKey);
                    ImGui::TextWrapped("Resolved: %s", resolved.c_str());
                }
                else
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.55f, 1.0f));
                    ImGui::TextWrapped("Key missing in active locale (will show fallback at runtime).");
                    ImGui::PopStyleColor();
                }
            } });

        // 3D Components
        DrawComponent<MeshComponent>("Mesh", entity, [entity, scene = m_Context](auto& component) mutable
                                     {
            ImGui::Text("Mesh Source: %s", component.m_MeshSource ? "Loaded" : "None");

            // Baked GI (issue #439): marks this entity for the scene lightmap
            // bake. Toggling stales any existing bake (the key covers the
            // static-entity set), which the runtime detects on its own.
            ImGui::Checkbox("Lightmap Static", &component.m_LightmapStatic);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Bake this entity's indirect lighting into the scene lightmap.\n"
                                  "Requires a re-bake (Scene > Bake Lightmaps) after changes.");
            }

            if (component.m_MeshSource)
            {
                ImGui::Text("Submeshes: %d", component.m_MeshSource->GetSubmeshes().Num());
                ImGui::Text("Vertices: %d", component.m_MeshSource->GetVertices().Num());
                ImGui::Text("Shadow VA: %s", component.m_MeshSource->HasShadowVertexArray() ? "Yes" : "No");

                // On-demand mesh analysis via meshoptimizer
                if (ImGui::TreeNode("Mesh Analysis"))
                {
                    static MeshAnalysis s_CachedAnalysis;
                    static AssetHandle s_AnalyzedHandle{0};
                    static u64 s_AnalyzedGeneration = 0;
                    static const MeshSource* s_AnalyzedSource = nullptr;

                    AssetHandle currentHandle = component.m_MeshSource->GetHandle();
                    u64 currentGeneration = component.m_MeshSource->GetGeneration();
                    const MeshSource* currentSource = component.m_MeshSource.get();
                    if (s_AnalyzedSource != currentSource || s_AnalyzedGeneration != currentGeneration || s_AnalyzedHandle != currentHandle)
                    {
                        s_CachedAnalysis = MeshOptimization::AnalyzeMesh(*component.m_MeshSource);
                        s_AnalyzedSource = currentSource;
                        s_AnalyzedGeneration = currentGeneration;
                        s_AnalyzedHandle = currentHandle;
                    }
                    ImGui::Text("Triangles: %u", s_CachedAnalysis.TriangleCount);
                    ImGui::Text("ACMR: %.3f (lower=better)", s_CachedAnalysis.ACMR);
                    ImGui::Text("ATVR: %.3f (ideal=1.0)", s_CachedAnalysis.ATVR);
                    ImGui::Text("Overdraw: %.3f (ideal=1.0)", s_CachedAnalysis.Overdraw);
                    ImGui::Text("Fetch Overfetch: %.3f (ideal=1.0)", s_CachedAnalysis.OverfetchRatio);
                    ImGui::TreePop();
                }
            }

            // Import static model from file
            if (ImGui::Button("Import Static Model..."))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "3D Models (*.obj;*.fbx;*.gltf;*.glb)\0*.obj;*.fbx;*.gltf;*.glb\0"
                    "Wavefront OBJ (*.obj)\0*.obj\0"
                    "FBX (*.fbx)\0*.fbx\0"
                    "glTF (*.gltf;*.glb)\0*.gltf;*.glb\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    auto model = Ref<Model>::Create(filepath);
                    if (ModelImporter::PopulateStaticEntity(entity, model))
                    {
                        OLO_CORE_INFO("Imported static model: {} ({} meshes combined)", filepath, model->GetMeshCount());
                    }
                    else
                    {
                        OLO_CORE_ERROR("Failed to load model: {}", filepath);
                    }
                }
            }

            ImGui::SameLine();

            // Import animated model from file (adds skeleton, animation components)
            if (ImGui::Button("Import Animated Model..."))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "Animated Models (*.fbx;*.gltf;*.glb)\0*.fbx;*.gltf;*.glb\0"
                    "FBX (*.fbx)\0*.fbx\0"
                    "glTF (*.gltf;*.glb)\0*.gltf;*.glb\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    auto animatedModel = Ref<AnimatedModel>::Create(filepath);
                    if (animatedModel && !animatedModel->GetMeshes().empty())
                    {
                        // Wire MeshComponent / SkeletonComponent / AnimationStateComponent /
                        // MaterialComponent from the model via the shared importer (same logic
                        // used by viewport drag-drop and scene deserialization).
                        ModelImportResult importResult =
                            ModelImporter::PopulateAnimatedEntity(entity, animatedModel, filepath);
                        OLO_CORE_INFO("Imported animated model: {} ({} meshes, {} animations, skeleton: {})",
                                      filepath, animatedModel->GetMeshes().size(),
                                      animatedModel->GetAnimations().size(),
                                      animatedModel->HasSkeleton() ? "yes" : "no");
                        if (!animatedModel->HasAnimations())
                        {
                            OLO_CORE_WARN("Animated model has no animations: {}", filepath);
                        }

                        // Record undo for the components the import newly added. The MeshComponent
                        // edit itself is captured by DrawComponent's copy-before/after tracking.
                        auto* cmdHistory = s_DrawComponentCmdHistory;
                        auto cmdScene = s_DrawComponentScene;
                        if (cmdHistory && cmdScene)
                        {
                            UUID entityUUID = entity.GetUUID();
                            auto compound = std::make_unique<CompoundCommand>("Import Animated Model");
                            if (importResult.AddedMaterialComponent)
                            {
                                compound->Add(std::make_unique<AddComponentCommand<MaterialComponent>>(cmdScene, entityUUID));
                            }
                            if (importResult.AddedSkeletonComponent)
                            {
                                compound->Add(std::make_unique<AddComponentCommand<SkeletonComponent>>(cmdScene, entityUUID));
                            }
                            if (importResult.AddedAnimationStateComponent)
                            {
                                compound->Add(std::make_unique<AddComponentCommand<AnimationStateComponent>>(cmdScene, entityUUID));
                            }
                            if (importResult.AddedMorphTargetComponent)
                            {
                                compound->Add(std::make_unique<AddComponentCommand<MorphTargetComponent>>(cmdScene, entityUUID));
                            }
                            if (!compound->IsEmpty())
                            {
                                cmdHistory->PushAlreadyExecuted(std::move(compound));
                            }
                        }
                    }
                    else
                    {
                        OLO_CORE_ERROR("Failed to load animated model: {}", filepath);
                    }
                }
            }

            // Primitive mesh creation dropdown
            const char* primitives[] = { "Create Primitive...", "Cube", "Sphere", "Plane", "Cylinder", "Cone", "Icosphere", "Torus" };
            static int currentPrimitive = 0;
            ImGui::SetNextItemWidth(150.0f);
            if (ImGui::Combo("##PrimitiveCombo", &currentPrimitive, primitives, IM_ARRAYSIZE(primitives)))
            {
                Ref<Mesh> mesh = nullptr;
                switch (currentPrimitive)
                {
                case 1: mesh = MeshPrimitives::CreateCube(); break;
                case 2: mesh = MeshPrimitives::CreateSphere(); break;
                case 3: mesh = MeshPrimitives::CreatePlane(); break;
                case 4: mesh = MeshPrimitives::CreateCylinder(); break;
                case 5: mesh = MeshPrimitives::CreateCone(); break;
                case 6: mesh = MeshPrimitives::CreateIcosphere(); break;
                case 7: mesh = MeshPrimitives::CreateTorus(); break;
                }
                if (mesh)
                {
                    component.m_MeshSource = mesh->GetMeshSource();
                    component.m_Primitive = static_cast<MeshPrimitive>(currentPrimitive);
                }
                currentPrimitive = 0; // Reset selection
            }

            // Clear mesh button
            if (component.m_MeshSource)
            {
                if (ImGui::Button("Clear Mesh"))
                {
                    component.m_MeshSource.Reset();
                    component.m_Primitive = MeshPrimitive::None;
                }
            } });

        DrawComponent<InstancedMeshComponent>("Instanced Mesh", entity, [entity](auto& component)
                                              {
            // Inspector: read-only summary of the component's resource
            // bindings + flag editors + a basic scatter-brush MVP for inline
            // placements. Procedural density / slope-aware surface scatter is
            // a dedicated viewport-tool feature — the scatter brush in this
            // panel, whose math is pinned by ScatterBrushMathTest.
            // The volume-scatter controls below let an author drop N random
            // placements in an authored AABB via a single button — enough
            // for a working foliage demo without leaving the inspector.
            ImGui::Text("Mesh Source: %s", component.MeshSource ? "Loaded" : "None");
            if (component.MeshSource)
            {
                ImGui::Text("Submeshes: %d", component.MeshSource->GetSubmeshes().Num());
            }
            ImGui::Text("Override Material: %s", component.OverrideMaterial ? "Set" : "None");
            ImGui::Text("Inline Instance Count: %d", component.Instances.Num());
            ImGui::Text("Placement Asset Handle: %llu", static_cast<unsigned long long>(component.PlacementAssetHandle));
            ImGui::Separator();
            ImGui::Checkbox("Frustum Cull Per Instance", &component.FrustumCullPerInstance);
            ImGui::Checkbox("Cast Shadows", &component.CastShadows);
            ImGui::DragFloat("Cull Distance", &component.CullDistance, 1.0f, 0.0f, 100000.0f, "%.1f m");
            ImGui::TextDisabled("0 disables distance culling");

            // Baked GI (issue #867). Unlike MeshComponent's flag this costs ONE
            // ATLAS REGION PER INSTANCE — each instance sits in different world
            // space and receives a different bounce, so they cannot share one.
            // The count is worth showing next to the checkbox: it is the number
            // the atlas budget has to absorb.
            ImGui::Checkbox("Lightmap Static", &component.LightmapStatic);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Bake indirect lighting for EVERY instance of this batch.\n"
                                  "Each instance gets its own atlas region, so a large batch needs a\n"
                                  "large atlas (Scene > Lightmap settings) or instances will be skipped.\n"
                                  "Requires a re-bake (Scene > Bake Lightmaps) after changes.");
            }
            if (component.LightmapStatic)
            {
                ImGui::SameLine();
                // Placement-asset instances are receivers too (the gather emits
                // one per instance from both lists), so a count of the inline
                // list alone understates the atlas pressure this very tooltip
                // exists to help the author judge.
                sizet regionCount = component.Instances.Num();
                if (component.PlacementAssetHandle != 0)
                {
                    if (auto placement = AssetManager::GetAsset<InstancePlacementAsset>(component.PlacementAssetHandle))
                    {
                        regionCount += placement->GetInstances().size();
                    }
                }
                ImGui::TextDisabled("(%zu region(s))", regionCount);
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Scatter Brush (MVP)");
            static i32 s_ScatterCount = 100;
            static glm::vec3 s_ScatterMin = glm::vec3(-10.0f, 0.0f, -10.0f);
            static glm::vec3 s_ScatterMax = glm::vec3( 10.0f, 0.0f,  10.0f);
            static f32 s_ScatterScaleMin = 0.8f;
            static f32 s_ScatterScaleMax = 1.2f;
            static bool s_ScatterRandomYRot = true;
            // Poisson-disc sampling (Bridson 2007) avoids the clumpy
            // clusters that uniform-random produces — important for
            // foliage scatter where uniform distribution looks artificial.
            // Disabled by default; when enabled the `Count` slider becomes
            // a *budget* (the algorithm stops earlier if the XZ footprint
            // can't fit `Count` non-overlapping discs).
            static bool s_ScatterUsePoisson = false;
            static f32 s_ScatterPoissonRadius = 1.5f;
            ImGui::SliderInt("Count", &s_ScatterCount, 1, 5000);
            ImGui::DragFloat3("AABB Min", &s_ScatterMin.x, 0.5f);
            ImGui::DragFloat3("AABB Max", &s_ScatterMax.x, 0.5f);
            ImGui::DragFloatRange2("Scale", &s_ScatterScaleMin, &s_ScatterScaleMax, 0.01f, 0.01f, 10.0f);
            ImGui::Checkbox("Random Y Rotation", &s_ScatterRandomYRot);
            ImGui::Checkbox("Poisson Disc (no clumps)", &s_ScatterUsePoisson);
            if (s_ScatterUsePoisson)
            {
                ImGui::DragFloat("Min Spacing (XZ)", &s_ScatterPoissonRadius, 0.05f, 0.05f, 50.0f, "%.2f m");
                ImGui::TextDisabled("Y is uniform-random inside [Min.y, Max.y]");
            }
            if (ImGui::Button("Scatter Append"))
            {
                // Deterministic RNG via seed-from-frame is too unstable for
                // editor authoring (re-clicking yields the same set), so we
                // pull entropy from std::random_device. Authored result lives
                // in the component's Instances list and is YAML-persisted
                // by SceneSerializer like any other inline placement.
                std::random_device rd;
                std::mt19937 rng(rd());
                std::uniform_real_distribution<f32> distY(s_ScatterMin.y, s_ScatterMax.y);
                std::uniform_real_distribution<f32> distScale(s_ScatterScaleMin, s_ScatterScaleMax);
                std::uniform_real_distribution<f32> distRot(0.0f, 6.2831853f);

                // Build the XZ position list. Two strategies:
                //   - Uniform-random: classic per-instance independent draws.
                //   - Poisson disc (Bridson 2007): grid-accelerated rejection
                //     so no two samples are closer than `r` on the XZ plane.
                std::vector<glm::vec2> xzPositions;
                xzPositions.reserve(static_cast<sizet>(s_ScatterCount));
                if (!s_ScatterUsePoisson)
                {
                    std::uniform_real_distribution<f32> distX(s_ScatterMin.x, s_ScatterMax.x);
                    std::uniform_real_distribution<f32> distZ(s_ScatterMin.z, s_ScatterMax.z);
                    for (i32 i = 0; i < s_ScatterCount; ++i)
                        xzPositions.emplace_back(distX(rng), distZ(rng));
                }
                else
                {
                    // Bridson 2007: 2D Poisson-disc sampling with a uniform
                    // grid for O(1) neighbour queries. `Count` acts as the
                    // budget — the algorithm stops either when the active
                    // list empties (footprint saturated) or when the budget
                    // is reached, whichever comes first.
                    const f32 r = std::max(0.05f, s_ScatterPoissonRadius);
                    const f32 minX = s_ScatterMin.x, maxX = s_ScatterMax.x;
                    const f32 minZ = s_ScatterMin.z, maxZ = s_ScatterMax.z;
                    if (maxX > minX && maxZ > minZ)
                    {
                        const f32 cellSize = r * 0.7071067811865475f; // r / sqrt(2)
                        const i32 cellsX = std::max(1, static_cast<i32>(std::ceil((maxX - minX) / cellSize)));
                        const i32 cellsZ = std::max(1, static_cast<i32>(std::ceil((maxZ - minZ) / cellSize)));
                        std::vector<i32> grid(static_cast<sizet>(cellsX * cellsZ), -1);
                        auto cellIndex = [&minX, &minZ, &cellSize, &cellsX, &cellsZ](f32 x, f32 z) -> std::pair<i32, i32>
                        {
                            i32 cx = std::clamp(static_cast<i32>((x - minX) / cellSize), 0, cellsX - 1);
                            i32 cz = std::clamp(static_cast<i32>((z - minZ) / cellSize), 0, cellsZ - 1);
                            return { cx, cz };
                        };

                        std::uniform_real_distribution<f32> distX(minX, maxX);
                        std::uniform_real_distribution<f32> distZ(minZ, maxZ);
                        std::uniform_real_distribution<f32> distAngle(0.0f, 6.2831853f);
                        std::uniform_real_distribution<f32> distRadiusFactor(1.0f, 2.0f);

                        // Seed: one uniformly chosen point.
                        const glm::vec2 seed{ distX(rng), distZ(rng) };
                        xzPositions.push_back(seed);
                        auto [scx, scz] = cellIndex(seed.x, seed.y);
                        grid[scz * cellsX + scx] = 0;
                        std::vector<i32> activeList = { 0 };

                        // k = 30 is Bridson's recommended sample-per-point
                        // budget — at higher k the algorithm produces a
                        // slightly denser packing but spends more time per
                        // candidate. 30 is the empirical knee.
                        constexpr i32 kCandidatesPerActive = 30;
                        while (!activeList.empty() && static_cast<i32>(xzPositions.size()) < s_ScatterCount)
                        {
                            std::uniform_int_distribution<sizet> distActive(0, activeList.size() - 1);
                            const sizet activeSlot = distActive(rng);
                            const glm::vec2 base = xzPositions[static_cast<sizet>(activeList[activeSlot])];
                            bool found = false;
                            for (i32 c = 0; c < kCandidatesPerActive; ++c)
                            {
                                const f32 angle = distAngle(rng);
                                const f32 radius = r * distRadiusFactor(rng);
                                const glm::vec2 cand{ base.x + std::cos(angle) * radius,
                                                       base.y + std::sin(angle) * radius };
                                if (cand.x < minX || cand.x > maxX || cand.y < minZ || cand.y > maxZ)
                                    continue;

                                // Reject if any neighbour in the 5x5 grid
                                // window is within `r`. 5x5 (not 3x3) is
                                // required because annulus candidates can
                                // sit at distance up to 2r from `base` and
                                // we need to check cells they might touch.
                                auto [ccx, ccz] = cellIndex(cand.x, cand.y);
                                bool tooClose = false;
                                for (i32 dz = -2; dz <= 2 && !tooClose; ++dz)
                                {
                                    for (i32 dx = -2; dx <= 2 && !tooClose; ++dx)
                                    {
                                        const i32 nx = ccx + dx;
                                        const i32 nz = ccz + dz;
                                        if (nx < 0 || nx >= cellsX || nz < 0 || nz >= cellsZ)
                                            continue;
                                        const i32 idx = grid[nz * cellsX + nx];
                                        if (idx < 0)
                                            continue;
                                        const glm::vec2 other = xzPositions[static_cast<sizet>(idx)];
                                        if (glm::distance(cand, other) < r)
                                            tooClose = true;
                                    }
                                }
                                if (tooClose)
                                    continue;

                                xzPositions.push_back(cand);
                                const i32 newIdx = static_cast<i32>(xzPositions.size()) - 1;
                                grid[ccz * cellsX + ccx] = newIdx;
                                activeList.push_back(newIdx);
                                found = true;
                                break;
                            }
                            if (!found)
                            {
                                // Saturated around this point — retire it.
                                activeList[activeSlot] = activeList.back();
                                activeList.pop_back();
                            }
                        }
                    }
                }

                component.Instances.Reserve(component.Instances.Num() + xzPositions.size());
                for (const auto& xz : xzPositions)
                {
                    InstanceData inst;
                    glm::vec3 pos(xz.x, distY(rng), xz.y);
                    f32 scale = distScale(rng);
                    f32 yaw = s_ScatterRandomYRot ? distRot(rng) : 0.0f;
                    glm::mat4 t = glm::translate(glm::mat4(1.0f), pos);
                    glm::mat4 r = glm::rotate(glm::mat4(1.0f), yaw, glm::vec3(0, 1, 0));
                    glm::mat4 s = glm::scale(glm::mat4(1.0f), glm::vec3(scale));
                    inst.Transform = t * r * s;
                    inst.Normal = glm::transpose(glm::inverse(inst.Transform));
                    inst.PrevTransform = inst.Transform;
                    component.Instances.Add(inst);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear Inline"))
            {
                component.Instances.Reset();
            }
            if (entity.HasComponent<CrowdAnimationComponent>() && !component.Instances.IsEmpty())
            {
                static int selectedMember = 0;
                selectedMember = std::clamp(selectedMember, 0, static_cast<int>(component.Instances.Num() - 1));
                ImGui::SliderInt("Crowd member", &selectedMember, 0, component.Instances.Num() - 1);
                const auto& member = component.Instances[selectedMember];
                i32 clip = member.GetCrowdClipIndex();
                f32 phase = member.Custom;
                const bool clipChanged = ImGui::InputInt("Clip index (-1 inherits)", &clip);
                const bool phaseChanged = ImGui::DragFloat("Phase offset (cycles)", &phase, 0.01f);
                if (clipChanged || phaseChanged)
                    component.SetInstanceAnimation(selectedMember, clip, phase);
            } });

        DrawComponent<ModelComponent>("Model", entity, [](auto& component)
                                      {
            ImGui::Text("Model: %s", component.IsLoaded() ? "Loaded" : "None");

            if (component.IsLoaded())
            {
                ImGui::Text("Meshes: %zu", component.m_Model->GetMeshCount());
                if (!component.m_FilePath.empty())
                {
                    // Show just the filename, not the full path
                    auto lastSlash = component.m_FilePath.find_last_of("/\\");
                    std::string filename = (lastSlash != std::string::npos)
                        ? component.m_FilePath.substr(lastSlash + 1)
                        : component.m_FilePath;
                    ImGui::Text("File: %s", filename.c_str());
                }
            }

            ImGui::Checkbox("Visible", &component.m_Visible);

            // Baked GI (issue #867). A model contributes one region per DISTINCT
            // MeshSource, which for a cached .omesh model is exactly one for the
            // whole model and for a fresh import is one per mesh.
            ImGui::Checkbox("Lightmap Static", &component.m_LightmapStatic);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Bake this model's indirect lighting into the scene lightmap.\n"
                                  "Requires a re-bake (Scene > Bake Lightmaps) after changes.");
            }

            // Import model from file
            if (ImGui::Button("Import Model...##ModelComponent"))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "3D Models (*.obj;*.fbx;*.gltf;*.glb)\0*.obj;*.fbx;*.gltf;*.glb\0"
                    "Wavefront OBJ (*.obj)\0*.obj\0"
                    "FBX (*.fbx)\0*.fbx\0"
                    "glTF (*.gltf;*.glb)\0*.gltf;*.glb\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    component.m_FilePath = filepath;
                    component.Reload();
                    if (component.IsLoaded())
                    {
                        OLO_CORE_INFO("Imported model with materials: {} ({} meshes)",
                            filepath, component.m_Model->GetMeshCount());
                    }
                    else
                    {
                        OLO_CORE_ERROR("Failed to load model: {}", filepath);
                    }
                }
            }

            // Reload button
            if (component.IsLoaded())
            {
                ImGui::SameLine();
                if (ImGui::Button("Reload##ModelComponent"))
                {
                    component.Reload();
                }

                ImGui::SameLine();
                if (ImGui::Button("Clear##ModelComponent"))
                {
                    component.m_Model.Reset();
                    component.m_FilePath.clear();
                }
            } });

        DrawComponent<LODGroupComponent>("LOD Group", entity, [entity](auto& component)
                                         {
            ImGui::Checkbox("Enabled", &component.m_Enabled);
            ImGui::DragFloat("LOD Bias", &component.m_LODGroup.Bias, 0.01f, 0.01f, 10.0f, "%.2f");

            ImGui::Separator();
            // m_AutoGenerated records PROVENANCE, so only the two actions that change
            // where a level's geometry came from touch it: Generate LODs sets it, and
            // re-pointing a level at a real asset clears it. Distance drags, adds and
            // removes deliberately leave it alone — they do not change whether the
            // chain's meshes can be persisted, which the serializer decides separately
            // by inspecting the level handles (issue #711).
            ImGui::Text("LOD Levels: %d", component.m_LODGroup.Levels.Num());
            if (component.m_LODGroup.HasErrorData())
            {
                ImGui::TextDisabled("Selected by pixel error (threshold in Renderer Settings).");
            }
            else
            {
                ImGui::TextDisabled("Selected by camera distance (no generated error data).");
            }

            i32 removeIndex = -1;
            bool needsResort = false;
            for (sizet i = 0; i < component.m_LODGroup.Levels.Num(); ++i)
            {
                auto& level = component.m_LODGroup.Levels[i];
                ImGui::PushID(static_cast<int>(i));

                ImGui::Text("LOD %zu", i);
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20.0f);
                if (ImGui::Button("X"))
                {
                    removeIndex = static_cast<i32>(i);
                }

                ImGui::Text("Mesh Handle: %llu", static_cast<unsigned long long>(level.MeshHandle));

                // Drag-drop target for mesh asset
                if (ImGui::BeginDragDropTarget())
                {
                    if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_MODEL"))
                    {
                        std::filesystem::path meshPath = PathFromUtf8Payload(*payload);
                        auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                        if (assetManager)
                        {
                            AssetHandle handle = assetManager->ImportAsset(meshPath);
                            if (handle != 0)
                            {
                                level.MeshHandle = handle;
                                // This level now names a real, file-backed asset, so
                                // the chain is no longer purely generated. Once every
                                // level is like this the serializer can persist them
                                // verbatim; until then the remaining memory-only
                                // handles still force the derived path.
                                component.m_AutoGenerated = false;
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                f32 prevDistance = level.MaxDistance;
                ImGui::DragFloat("Max Distance", &level.MaxDistance, 1.0f, 0.0f, 100000.0f, "%.1f");

                if (!Math::BitwiseEqual(level.MaxDistance, prevDistance))
                {
                    needsResort = true;
                }

                ImGui::Text("Triangles: %u", level.TriangleCount);
                // Generated error is read-only: it is a measurement of the
                // simplification that produced this level, not a tuning knob.
                ImGui::Text("Error: %.4f", static_cast<double>(level.Error));

                ImGui::PopID();
                ImGui::Separator();
            }

            if (removeIndex >= 0)
            {
                component.m_LODGroup.Levels.RemoveAt(removeIndex, 1, EAllowShrinking::No);
            }

            if (needsResort && component.m_LODGroup.Levels.Num() > 1)
            {
                std::ranges::sort(component.m_LODGroup.Levels,
                          [](const LODLevel& a, const LODLevel& b) { return a.MaxDistance < b.MaxDistance; });
            }

            if (ImGui::Button("Add LOD Level"))
            {
                f32 nextDistance = component.m_LODGroup.Levels.IsEmpty()
                    ? 50.0f
                    : component.m_LODGroup.Levels.Last().MaxDistance + 50.0f;
                component.m_LODGroup.Levels.Emplace(AssetHandle{0}, nextDistance);
            }

            // Auto-generate LODs from the entity's mesh source
            if (entity.HasComponent<MeshComponent>())
            {
                auto& meshComp = entity.GetComponent<MeshComponent>();
                // Any submesh count: a multi-material mesh gets one level per step with every
                // submesh kept (issue #1927). A mesh with no submesh draws nothing anyway.
                if (meshComp.m_MeshSource && !meshComp.m_MeshSource->GetSubmeshes().IsEmpty())
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Generate LODs"))
                    {
                        // Remove only previously generated (owned) LOD assets to avoid
                        // deleting shared or user-assigned memory-only assets.
                        for (const auto& handle : component.m_GeneratedLODHandles)
                        {
                            if (handle != 0 && AssetManager::IsMemoryAsset(handle))
                            {
                                AssetManager::RemoveAsset(handle);
                            }
                        }
                        component.m_GeneratedLODHandles.Reset();

                        // Register the base mesh as a memory asset so LOD 0 has a valid handle
                        auto baseMesh = Ref<Mesh>::Create(meshComp.m_MeshSource, 0);
                        AssetHandle const baseHandle = AssetManager::AddMemoryOnlyAsset(baseMesh);
                        component.m_GeneratedLODHandles.Add(baseHandle);

                        // Auto chain (issue #711): halves triangles per level and
                        // records each level's error, so selection needs no authored
                        // distances. Same generator the import path runs.
                        //
                        // Bias is a user setting, not part of the generated chain, so
                        // it is carried across the wholesale group replacement below —
                        // otherwise pressing this button silently resets it to 1.0.
                        f32 const previousBias = component.m_LODGroup.Bias;
                        component.m_LODGroup = MeshOptimization::GenerateAutoLODGroup(
                            *meshComp.m_MeshSource, baseHandle);
                        component.m_LODGroup.Bias = previousBias;
                        // Derived data: the levels name memory-only assets, so the
                        // scene serializer regenerates rather than persists them.
                        component.m_AutoGenerated = true;

                        // Track all generated LOD handles (skip LOD 0 which is the base)
                        for (sizet li = 1; li < component.m_LODGroup.Levels.Num(); ++li)
                        {
                            component.m_GeneratedLODHandles.Add(
                                component.m_LODGroup.Levels[li].MeshHandle);
                        }
                    }
                }
            } });

        DrawComponent<TileRendererComponent>("Tile Renderer", entity, [](auto& component)
                                             {
            // Tile mesh info
            ImGui::Text("Tile Mesh: %s", component.TileMesh ? "Assigned" : "None");

            // Drag-drop target for tile mesh
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_MODEL"))
                {
                    std::filesystem::path meshPath = PathFromUtf8Payload(*payload);
                    auto model = Ref<Model>::Create(meshPath.string());
                    if (model && model->GetMeshCount() > 0)
                    {
                        auto combinedMeshSource = model->CreateCombinedMeshSource();
                        if (combinedMeshSource)
                        {
                            component.TileMesh = Ref<Mesh>::Create(combinedMeshSource, 0);
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (component.TileMesh && ImGui::Button("Clear Mesh"))
            {
                component.TileMesh = nullptr;
            }

            ImGui::Separator();

            // Grid dimensions
            i32 width = static_cast<i32>(component.Width);
            i32 height = static_cast<i32>(component.Height);
            if (ImGui::DragInt("Width", &width, 1.0f, 1, 256))
            {
                component.ResizeGrid(static_cast<u32>(std::clamp(width, 1, 256)), component.Height);
            }
            if (ImGui::DragInt("Height", &height, 1.0f, 1, 256))
            {
                component.ResizeGrid(component.Width, static_cast<u32>(std::clamp(height, 1, 256)));
            }

            ImGui::DragFloat("Tile Size", &component.TileSize, 0.1f, 0.01f, 100.0f, "%.2f");

            ImGui::Separator();

            // Material palette
            ImGui::Text("Materials: %d", component.Materials.Num());

            i32 removeIdx = -1;
            auto materialCount = component.Materials.Num();
            for (sizet i = 0; i < materialCount; ++i)
            {
                auto& mat = component.Materials[i];
                ImGui::PushID(static_cast<int>(i));

                ImGui::Text("Material %zu", i);
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20.0f);
                if (component.Materials.Num() > 1 && ImGui::Button("X"))
                {
                    removeIdx = static_cast<i32>(i);
                }

                auto baseColor = mat.GetBaseColorFactor();
                if (glm::vec3 albedo(baseColor.r, baseColor.g, baseColor.b); ImGui::ColorEdit3("Albedo", glm::value_ptr(albedo)))
                {
                    mat.SetBaseColorFactor(glm::vec4(albedo, 1.0f));
                }

                if (auto metallic = mat.GetMetallicFactor(); ImGui::DragFloat("Metallic", &metallic, 0.01f, 0.0f, 1.0f, "%.2f"))
                {
                    mat.SetMetallicFactor(metallic);
                }

                if (auto roughness = mat.GetRoughnessFactor(); ImGui::DragFloat("Roughness", &roughness, 0.01f, 0.0f, 1.0f, "%.2f"))
                {
                    mat.SetRoughnessFactor(roughness);
                }

                ImGui::PopID();
                ImGui::Separator();
            }

            if (removeIdx >= 0)
            {
                u8 removedIdx = static_cast<u8>(removeIdx);
                component.Materials.RemoveAt(removeIdx, 1, EAllowShrinking::No);
                // Remap MaterialIDs: shift indices down, clamp deleted references
                for (auto& id : component.MaterialIDs)
                {
                    if (id == removedIdx)
                        id = 0;
                    else if (id > removedIdx)
                        --id;
                    else { /* No additional handling required. */ }
                }
            }

            if (component.Materials.Num() < 255 && ImGui::Button("Add Material"))
            {
                component.Materials.Emplace();
            }

            ImGui::Separator();

            // Per-cell material ID editor
            auto expectedSize = static_cast<sizet>(component.Width) * component.Height;
            if (!component.Materials.IsEmpty() && component.Width > 0 && component.Height > 0
                && component.MaterialIDs.Num() == expectedSize && ImGui::TreeNode("Tile Grid"))
            {
                auto maxIdx = static_cast<u8>(std::min<sizet>(component.Materials.Num() - 1, 255));

                // Compute visible column range to avoid creating hundreds of off-screen widgets
                constexpr f32 cellWidgetWidth = 34.0f; // 30px widget + ~4px spacing
                auto visibleCols = std::max(1u, static_cast<u32>(ImGui::GetContentRegionAvail().x / cellWidgetWidth));
                static u32 colOffset = 0;
                if (visibleCols < component.Width)
                {
                    i32 off = static_cast<i32>(colOffset);
                    ImGui::SliderInt("Col Offset", &off, 0, static_cast<i32>(component.Width - visibleCols));
                    colOffset = static_cast<u32>(std::max(0, off));
                }
                else
                {
                    colOffset = 0;
                }
                // Clamp colOffset so it stays valid after grid resize
                u32 maxColOffset = (component.Width > visibleCols) ? (component.Width - visibleCols) : 0;
                colOffset = std::min(colOffset, maxColOffset);
                u32 colEnd = std::min(colOffset + visibleCols, component.Width);

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(component.Height));
                while (clipper.Step())
                {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    {
                        ImGui::PushID(row);
                        for (u32 col = colOffset; col < colEnd; ++col)
                        {
                            if (col > colOffset)
                                ImGui::SameLine();

                            auto idx = static_cast<sizet>(row) * component.Width + col;
                            i32 matId = component.MaterialIDs[idx];
                            ImGui::PushID(static_cast<int>(col));
                            ImGui::SetNextItemWidth(30.0f);
                            if (ImGui::DragInt("##cell", &matId, 1.0f, 0, static_cast<i32>(maxIdx)))
                            {
                                component.MaterialIDs[idx] = static_cast<u8>(
                                    std::clamp(matId, 0, static_cast<i32>(maxIdx)));
                            }
                            ImGui::PopID();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::TreePop();
            } });

        DrawComponent<MaterialComponent>("Material", entity, [](auto& component)
                                         {
            // Material Presets Dropdown
            const char* presets[] = { "Custom", "Default", "Metallic", "Rough Plastic", "Polished Metal", "Rubber", "Glass", "Gold", "Silver", "Copper", "Wood", "Marble" };
            if (static int currentPreset = 0; ImGui::Combo("Preset", &currentPreset, presets, IM_ARRAYSIZE(presets)))
            {
                switch (currentPreset)
                {
                    case 1: // Default
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.8f, 0.8f, 0.8f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.5f);
                        break;
                    case 2: // Metallic
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.9f, 0.9f, 1.0f));
                        component.m_Material.SetMetallicFactor(1.0f);
                        component.m_Material.SetRoughnessFactor(0.2f);
                        break;
                    case 3: // Rough Plastic
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.2f, 0.2f, 0.8f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.8f);
                        break;
                    case 4: // Polished Metal
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.95f, 0.95f, 0.95f, 1.0f));
                        component.m_Material.SetMetallicFactor(1.0f);
                        component.m_Material.SetRoughnessFactor(0.05f);
                        break;
                    case 5: // Rubber
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.1f, 0.1f, 0.1f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.95f);
                        break;
                    case 6: // Glass
                        // Physically transmissive since issue #970: the preset
                        // used to fake glass with a 0.3 base-colour alpha, which
                        // only worked on a blended material and carried no IOR,
                        // no thickness and no absorption. It now authors the
                        // real KHR_materials_transmission / _ior / _volume set,
                        // so the same button produces glass the shading path
                        // actually understands.
                        component.m_Material.SetBaseColorFactor(glm::vec4(1.0f, 1.0f, 1.0f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.05f);
                        component.m_Material.SetTransmissionFactor(1.0f);
                        component.m_Material.SetIOR(kDefaultIOR);
                        // Thin-walled: a volume needs a thickness the author
                        // chooses, and guessing one here would tint the preset.
                        component.m_Material.SetThicknessFactor(0.0f);
                        component.m_Material.SetAttenuationColor(glm::vec3(1.0f));
                        component.m_Material.SetAttenuationDistance(std::numeric_limits<f32>::infinity());
                        break;
                    case 7: // Gold
                        component.m_Material.SetBaseColorFactor(glm::vec4(1.0f, 0.766f, 0.336f, 1.0f));
                        component.m_Material.SetMetallicFactor(1.0f);
                        component.m_Material.SetRoughnessFactor(0.3f);
                        break;
                    case 8: // Silver
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.972f, 0.960f, 0.915f, 1.0f));
                        component.m_Material.SetMetallicFactor(1.0f);
                        component.m_Material.SetRoughnessFactor(0.2f);
                        break;
                    case 9: // Copper
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.955f, 0.637f, 0.538f, 1.0f));
                        component.m_Material.SetMetallicFactor(1.0f);
                        component.m_Material.SetRoughnessFactor(0.25f);
                        break;
                    case 10: // Wood
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.55f, 0.35f, 0.2f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.7f);
                        break;
                    case 11: // Marble
                        component.m_Material.SetBaseColorFactor(glm::vec4(0.95f, 0.93f, 0.88f, 1.0f));
                        component.m_Material.SetMetallicFactor(0.0f);
                        component.m_Material.SetRoughnessFactor(0.15f);
                        break;
                    default:
                        break;
                }
                currentPreset = 0; // Reset to Custom after applying
            }

            ImGui::Separator();

            auto baseColor = component.m_Material.GetBaseColorFactor();
            if (glm::vec3 albedo(baseColor.r, baseColor.g, baseColor.b); ImGui::ColorEdit3("Albedo", glm::value_ptr(albedo)))
                component.m_Material.SetBaseColorFactor(glm::vec4(albedo, baseColor.a));

            if (f32 metallic = component.m_Material.GetMetallicFactor(); ImGui::DragFloat("Metallic", &metallic, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetMetallicFactor(metallic);

            if (f32 roughness = component.m_Material.GetRoughnessFactor(); ImGui::DragFloat("Roughness", &roughness, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRoughnessFactor(roughness);

            {
                const char* materialKinds[] = { "Generic", "Snow", "Skin", "Foliage" };
                static_assert(IM_ARRAYSIZE(materialKinds) == kMaterialKindCount,
                              "the Material Kind combo lost an entry — an unnamed kind would be unselectable "
                              "in the editor while every other surface still serialized it");
                if (int materialKind = static_cast<int>(component.m_Material.GetMaterialKind());
                    ImGui::Combo("Material Kind", &materialKind, materialKinds, IM_ARRAYSIZE(materialKinds)))
                {
                    component.m_Material.SetMaterialKind(static_cast<MaterialKind>(materialKind));
                }
            }

            // The skin profile slot, shown ONLY for a Skin material. A profile
            // picker on a generic material would be four pixels of dead UI and
            // an invitation to assign one that nothing reads.
            if (component.m_Material.GetMaterialKind() == MaterialKind::Skin)
            {
                const AssetHandle profileHandle = component.m_Material.GetSkinProfileHandle();
                std::string handleLabel = profileHandle != 0
                                              ? "Skin Profile: " + std::to_string(static_cast<u64>(profileHandle))
                                              : "Skin Profile: <none — drag a .oloskin here>";
                ImGui::Button(handleLabel.c_str(), ImVec2(-1.0f, 0.0f));
                if (ImGui::BeginDragDropTarget())
                {
                    // Generic CONTENT_BROWSER_ITEM + a type filter after import,
                    // the same arrangement every other asset slot in this panel
                    // uses: dropping the wrong file warns instead of binding
                    // something the renderer will later reject.
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                    {
                        std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                        if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                        {
                            AssetHandle handle = assetManager->ImportAsset(assetPath);
                            if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::SkinProfile)
                            {
                                component.m_Material.SetSkinProfileHandle(handle);
                            }
                            else if (handle != 0)
                            {
                                OLO_WARN("Drag-dropped asset is not a SkinProfile (type: {0})",
                                         AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                // ---- THE PER-MATERIAL THICKNESS (issue #1242) -----------
                //
                // EDITABLE HERE, unlike every profile field above, and the split
                // is the point: the scattering parameters are shared by every
                // material on the head, while the THICKNESS is what makes an ear
                // different from a cheek. One asset, many materials, each with
                // its own thickness — so the thickness lives on the material.
                //
                // In METRES, per glTF KHR_materials_volume, with the millimetre
                // equivalent shown beside it because 0.002 is a number no one
                // recognises as "a 2 mm ear".
                {
                    f32 thicknessFactor = component.m_Material.GetThicknessFactor();
                    if (ImGui::DragFloat("Thickness Factor (m)", &thicknessFactor, 0.0005f, 0.0f, 1.0f, "%.4f"))
                        component.m_Material.SetThicknessFactor(thicknessFactor);
                    ImGui::SameLine();
                    ImGui::TextDisabled("= %.2f mm", static_cast<f64>(thicknessFactor * 1000.0f));

                    // The thickness MAP slot — a per-pixel modulation of the
                    // factor above, red channel, unitless [0,1].
                    const bool hasMap = component.m_Material.HasThicknessMap();
                    ImGui::Button(hasMap ? "Thickness Map: assigned"
                                         : "Thickness Map: <none — drag a texture here>",
                                  ImVec2(-1.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                            // LINEAR, not sRGB: it is a thickness, not a colour.
                            // Loading it as sRGB would put a gamma curve through
                            // the optical depth and make thin regions read thick.
                            if (auto texture = Texture2D::Create(assetPath.string(), /*srgb=*/false);
                                texture && texture->IsLoaded())
                            {
                                component.m_Material.SetThicknessMap(texture);
                            }
                            else
                            {
                                OLO_WARN("Drag-dropped thickness map could not be loaded: {0}", assetPath.string());
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (hasMap && ImGui::SmallButton("Clear##ThicknessMap"))
                        component.m_Material.SetThicknessMap(nullptr);
                }

                if (profileHandle != 0)
                {
                    if (ImGui::SmallButton("Clear##SkinProfile"))
                        component.m_Material.SetSkinProfileHandle(0);

                    // Read-only echo of the authored values, with their UNITS in
                    // the labels. A profile is a shared asset, so it is edited
                    // in its own file rather than here; what the inspector owes
                    // the user is the ability to see WHICH numbers this material
                    // ended up with, which is the half that goes wrong.
                    if (auto profile = AssetManager::GetAsset<SkinProfile>(profileHandle))
                    {
                        const SkinProfileParameters& parameters = profile->GetParameters();
                        ImGui::TextUnformatted(("Name: " + std::string(profile->GetName())).c_str());
                        ImGui::Text("Transport version: %s", std::string(ToString(parameters.EvaluationModel)).c_str());
                        ImGui::Text("Scatter colour (linear Rec.709): %.3f %.3f %.3f",
                                    static_cast<f64>(parameters.ScatterColor.r),
                                    static_cast<f64>(parameters.ScatterColor.g),
                                    static_cast<f64>(parameters.ScatterColor.b));
                        ImGui::Text("Scatter radius (mm): %.3f %.3f %.3f",
                                    static_cast<f64>(parameters.ScatterRadiusMM.r),
                                    static_cast<f64>(parameters.ScatterRadiusMM.g),
                                    static_cast<f64>(parameters.ScatterRadiusMM.b));
                        ImGui::Text("Thickness scale (m -> mm): %.1f", static_cast<f64>(parameters.ThicknessScale));
                        // The DERIVED number, not an authored one (issue #1241).
                        // The radii above are a mean free path; what the blur
                        // actually reaches is the Burley profile's 99.5% support
                        // built from them, and it is roughly eight times larger.
                        // Showing only the input is how "1.5 mm" becomes a
                        // surprise at 12 mm of visible bleed.
                        // EVERY DIFFUSING VERSION, and it is no longer a list
                        // kept here. #1368 appended version 6 and updated eight
                        // of the nine CPU lists; this was the ninth, so a
                        // version-6 head read "authored at transport version 0"
                        // in the inspector while it diffused on screen — the
                        // third time this exact readout has gone stale one
                        // version behind the renderer. SkinEvaluatesScreenSpace-
                        // Diffusion (Renderer/SkinDiffusion.h) is now the single
                        // list, so there is nothing here to forget.
                        if (SkinEvaluatesScreenSpaceDiffusion(parameters.EvaluationModel))
                        {
                            ImGui::Text("Diffusion reach (mm, derived): %.2f",
                                        static_cast<f64>(SkinDiffusionSupportRadiusMM(parameters)));
                        }
                        else
                        {
                            ImGui::TextDisabled("Not diffused — this profile is authored at transport version 0.");
                        }
                        ImGui::Text("Specular tint (linear Rec.709): %.3f %.3f %.3f",
                                    static_cast<f64>(parameters.SpecularTint.r),
                                    static_cast<f64>(parameters.SpecularTint.g),
                                    static_cast<f64>(parameters.SpecularTint.b));

                        // ---- THIN-REGION TRANSMISSION (issue #1242) --------
                        //
                        // Read-only like everything above it, for the same
                        // reason: a profile is a shared asset and is edited in
                        // its own file. What the inspector owes the author here
                        // is the ability to see WHY a backlit ear is not
                        // glowing, which is almost never the lobe's shape and
                        // almost always one of three data problems — the
                        // version, the strength, or a missing thickness.
                        // EVERY TRANSMITTING VERSION, through the single list,
                        // for the reason the diffusion readout above gives. This
                        // block went stale the same way and with a worse symptom:
                        // it does not say the wrong thing, it DISAPPEARS, so a
                        // version-6 ear that is not glowing offers the author no
                        // readout at all to explain why.
                        if (SkinEvaluatesThicknessTransmission(parameters.EvaluationModel))
                        {
                            ImGui::Text("Transmission: strength %.2f, anisotropy %.2f, power %.1f",
                                        static_cast<f64>(parameters.Transmission.Strength),
                                        static_cast<f64>(parameters.Transmission.Anisotropy),
                                        static_cast<f64>(parameters.Transmission.Power));

                            // THE DERIVED THICKNESS, in the units the transport
                            // actually uses. The author typed metres into
                            // Thickness Factor below and millimetres into the
                            // profile's scale; this is the product, which is the
                            // number the optical depth divides. Showing only the
                            // two inputs is how a factor-of-1000 slip survives.
                            const f32 thicknessMM = SkinThicknessBaseMM(component.m_Material.GetThicknessFactor(),
                                                                        parameters.ThicknessScale);
                            ImGui::Text("Thickness (mm, derived): %.3f%s", static_cast<f64>(thicknessMM),
                                        component.m_Material.HasThicknessMap() ? " x map" : " (uniform, no map)");

                            // THE THREE WAYS IT SILENTLY DOES NOTHING, each
                            // named. These mirror SkinTransmissionFallbackReason
                            // — the log counts them, and this says the same
                            // thing where the author is already looking.
                            if (!component.m_Material.HasAuthoredThickness())
                            {
                                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                                                   "No thickness authored — transmission is OFF. Set the skin "
                                                   "Thickness Factor (m) above.");
                            }
                            else if (parameters.Transmission.Strength <= 0.0f)
                            {
                                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                                                   "Transmission strength is 0 — the term is disabled by the "
                                                   "profile.");
                            }
                            if (component.m_Material.IsTransmissive())
                            {
                                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                                   "Also has KHR_materials_transmission — two transmission "
                                                   "closures. Skin's wins; set Transmission Factor to 0.");
                            }
                        }
                        else
                        {
                            ImGui::TextDisabled("No thin-region transmission — authored below transport version 2.");
                        }

                        // ---- LAYERED SPECULAR (issue #1243) ---------------
                        //
                        // Read-only like everything above it. What the
                        // inspector owes the author here is the ability to see
                        // why a head is NOT getting the sheen or the pore
                        // detail they authored, and — as with transmission —
                        // that is almost never the maths and almost always the
                        // version or a zeroed field.
                        if (SkinEvaluatesLayeredSpecular(parameters.EvaluationModel))
                        {
                            ImGui::Text("Specular lobes: mix %.2f, broad roughness x%.2f",
                                        static_cast<f64>(parameters.Specular.LobeMix),
                                        static_cast<f64>(parameters.Specular.LobeRoughnessScale));
                            ImGui::Text("Normal variance strength (sigma^2): %.2f",
                                        static_cast<f64>(parameters.Specular.NormalVarianceStrength));
                            ImGui::Text("Pore detail: base %.2f, +%.2f at full expression",
                                        static_cast<f64>(parameters.Specular.DetailStrength),
                                        static_cast<f64>(parameters.Specular.ExpressionDetailGain));

                            // THE DERIVED DETAIL STRENGTH, at whatever
                            // expression this entity is wearing RIGHT NOW. The
                            // two authored numbers above are inputs; this is
                            // the product the shader scales the pore band by,
                            // and it is the one that answers "why does the
                            // detail not change when the face moves?".
                            ImGui::Text("Detail now (derived): %.2f  (expression %.2f)",
                                        static_cast<f64>(SkinDetailStrength(
                                            parameters.Specular,
                                            component.m_Material.GetSkinExpressionDetail())),
                                        static_cast<f64>(component.m_Material.GetSkinExpressionDetail()));

                            // THE TWO WAYS IT SILENTLY DOES NOTHING, named. Both
                            // are legitimate authored states — they are the A/B
                            // control arms — so they are stated in the neutral
                            // colour rather than warned about.
                            if (parameters.Specular.LobeMix <= 0.0f)
                            {
                                ImGui::TextDisabled(
                                    "Lobe mix is 0 — one lobe. NOT the transport version 2 frame unless "
                                    "variance strength and both detail fields are 0 too: the filter still "
                                    "widens the roughness on its own.");
                            }
                            if (parameters.Specular.NormalVarianceStrength <= 0.0f)
                            {
                                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                                                   "Variance strength is 0 — pore filtering is OFF and this "
                                                   "surface will sparkle under camera motion.");
                            }
                            if (!component.m_Material.GetNormalMap())
                            {
                                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                                                   "No normal map — the pore band is taken out of one, so the "
                                                   "expression detail has nothing to scale.");
                            }
                        }
                        else
                        {
                            ImGui::TextDisabled("No layered specular — authored below transport version 3.");
                        }
                    }
                    else
                    {
                        // Loud in the UI too, not only in the log: this is the
                        // state a head is in after a merge dropped the asset.
                        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                           "Profile could not be loaded — shading with the default profile.");
                    }
                }
                else
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                       "No profile assigned — shading with the default profile.");
                }
            }

            // Physical glTF material extensions (issue #970):
            // KHR_materials_transmission, _ior and _volume. Collapsed by
            // default -- every field is neutral on an ordinary material, and a
            // section that is always open would imply otherwise.
            if (ImGui::TreeNodeEx("Transmission & Volume", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                if (f32 transmission = component.m_Material.GetTransmissionFactor();
                    ImGui::DragFloat("Transmission", &transmission, 0.01f, 0.0f, 1.0f))
                {
                    component.m_Material.SetTransmissionFactor(transmission);
                }

                // Range starts at 1.0 -- the physical floor for a dielectric.
                // The setter's own clamp is the real guard (it also accepts the
                // glTF 0.0 "no refraction" sentinel); this is just the drag box.
                if (f32 ior = component.m_Material.GetIOR(); ImGui::DragFloat("IOR", &ior, 0.005f, 1.0f, kMaxIOR))
                {
                    component.m_Material.SetIOR(ior);
                }

                ImGui::BeginDisabled(!component.m_Material.IsTransmissive());
                if (f32 thickness = component.m_Material.GetThicknessFactor();
                    ImGui::DragFloat("Thickness", &thickness, 0.01f, 0.0f, 100.0f))
                {
                    component.m_Material.SetThicknessFactor(thickness);
                }

                if (glm::vec3 attenuation = component.m_Material.GetAttenuationColor();
                    ImGui::ColorEdit3("Attenuation Color", glm::value_ptr(attenuation)))
                {
                    component.m_Material.SetAttenuationColor(attenuation);
                }

                // +infinity is the glTF default and cannot be typed into a drag
                // box, so it gets an explicit toggle rather than a sentinel
                // number the user has to know about.
                bool infiniteDistance = !std::isfinite(component.m_Material.GetAttenuationDistance());
                if (ImGui::Checkbox("Infinite Attenuation Distance", &infiniteDistance))
                {
                    component.m_Material.SetAttenuationDistance(
                        infiniteDistance ? std::numeric_limits<f32>::infinity() : 1.0f);
                }
                if (!infiniteDistance)
                {
                    // RE-READ after the checkbox, never a value captured before
                    // it: on the frame the box is unchecked the setter has just
                    // written 1.0, and a stale +inf here would show "inf" in the
                    // drag box and clamp to the max on the first nudge.
                    if (f32 distance = component.m_Material.GetAttenuationDistance();
                        ImGui::DragFloat("Attenuation Distance", &distance, 0.01f, kMinAttenuationDistance, 1000.0f))
                    {
                        component.m_Material.SetAttenuationDistance(distance);
                    }
                }
                ImGui::EndDisabled();

                if (!component.m_Material.IsTransmissive())
                {
                    ImGui::TextDisabled("Volume applies only while Transmission > 0.");
                }
                else if (!component.m_Material.HasVolume())
                {
                    ImGui::TextDisabled("Thin-walled: no absorption until Thickness > 0.");
                }

                ImGui::TreePop();
            }

            ImGui::Separator();

            // Shader Graph assignment
            {
                bool hasGraph = component.m_ShaderGraphHandle != 0;
                std::string currentLabel = hasGraph ? ("ShaderGraph: " + std::to_string(static_cast<u64>(component.m_ShaderGraphHandle))) : "None (Default PBR)";

                ImGui::Text("Shader Graph");
                ImGui::SameLine();

                ImGui::BeginDisabled();
                ImGui::Button(currentLabel.c_str());
                ImGui::EndDisabled();

                // Drop target for drag-and-drop from ContentBrowser
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_SHADERGRAPH"))
                    {
                        std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                        auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                        if (assetManager)
                        {
                            AssetHandle handle = assetManager->ImportAsset(assetPath);
                            if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::ShaderGraph)
                            {
                                if (auto graphAsset = AssetManager::GetAsset<ShaderGraphAsset>(handle))
                                {
                                    if (auto shader = graphAsset->CompileToShader("ShaderGraph_" + std::to_string(static_cast<u64>(handle))))
                                    {
                                        component.m_ShaderGraphHandle = handle;
                                        component.m_Material.SetShader(shader);
                                    }
                                    else
                                    {
                                        OLO_WARN("ShaderGraph {} failed to compile, not assigning to material", static_cast<u64>(handle));
                                    }
                                }
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                if (hasGraph)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Clear##ShaderGraph"))
                    {
                        component.m_ShaderGraphHandle = 0;
                        component.m_Material.SetShader(nullptr);
                    }

                    if (ImGui::Button("Recompile##ShaderGraph"))
                    {
                        if (auto graphAsset = AssetManager::GetAsset<ShaderGraphAsset>(component.m_ShaderGraphHandle))
                        {
                            graphAsset->MarkDirty();
                            if (auto shader = graphAsset->CompileToShader("ShaderGraph_" + std::to_string(static_cast<u64>(component.m_ShaderGraphHandle))))
                            {
                                component.m_Material.SetShader(shader);
                            }
                            else
                            {
                                OLO_WARN("ShaderGraph recompilation failed for handle {}", static_cast<u64>(component.m_ShaderGraphHandle));
                            }
                        }
                    }
                }
            } });

        // Per-imported-material patches (issue #1533). Each row names one IMPORTED
        // material of this entity's mesh and patches a copy of it. The status line
        // under each row says whether it applies: a typo in a material name patches
        // nothing, and an unpatched submesh looks entirely plausible on screen.
        DrawComponent<MaterialOverridesComponent>("Material Overrides", entity, [entity](auto& component) mutable
                                                  {
            // The imported table the scene's draw loops resolve this entity's
            // submeshes against (Scene::PrepareMaterialOverrides' callers). The
            // holders keep the table alive while the rows below read it.
            Ref<MeshSource> meshHolder;
            Ref<Model> modelHolder;
            std::span<const Ref<Material>> importedTable;
            if (entity.HasComponent<VirtualMeshComponent>() && entity.GetComponent<VirtualMeshComponent>().m_MeshSource != 0)
            {
                meshHolder = AssetManager::GetAsset<MeshSource>(entity.GetComponent<VirtualMeshComponent>().m_MeshSource);
            }
            if (!meshHolder && entity.HasComponent<MeshComponent>())
            {
                meshHolder = entity.GetComponent<MeshComponent>().m_MeshSource;
            }
            if (meshHolder)
            {
                importedTable = meshHolder->GetImportedMaterials();
            }
            else if (entity.HasComponent<ModelComponent>() && entity.GetComponent<ModelComponent>().m_Model)
            {
                modelHolder = entity.GetComponent<ModelComponent>().m_Model;
                importedTable = modelHolder->GetMaterials();
            }

            const ImVec4 warnColor(1.0f, 0.75f, 0.3f, 1.0f);
            if (entity.HasComponent<MaterialComponent>())
            {
                ImGui::TextColored(warnColor, "A Material component overrides every submesh: these overrides are inactive.");
            }
            if (importedTable.empty())
            {
                ImGui::TextColored(warnColor, "This entity's mesh carries no imported materials, so there is nothing to patch.");
            }

            i32 removeIndex = -1;
            for (i32 i = 0; i < component.m_Overrides.Num(); ++i)
            {
                ImGui::PushID(i);
                MaterialOverride& patch = component.m_Overrides[i];
                const std::string name(patch.MaterialName.ToView());
                const std::string header = "Override " + std::to_string(i) + ": " + (name.empty() ? std::string("<no material>") : name);
                if (ImGui::TreeNodeEx("##MaterialOverride", ImGuiTreeNodeFlags_DefaultOpen, "%s", header.c_str()))
                {
                    // Pick one of the mesh's imported names, or type one: the
                    // mesh may not be loaded while the scene is being authored.
                    if (ImGui::BeginCombo("Material", name.empty() ? "<none>" : name.c_str()))
                    {
                        for (const Ref<Material>& imported : importedTable)
                        {
                            if (!imported)
                                continue;
                            const std::string importedName(imported->GetName().ToView());
                            if (ImGui::Selectable(importedName.c_str(), importedName == name))
                                patch.MaterialName = importedName;
                        }
                        ImGui::EndCombo();
                    }
                    char nameBuffer[256];
                    ::memset(nameBuffer, 0, sizeof(nameBuffer));
                    std::strncpy(nameBuffer, name.c_str(), sizeof(nameBuffer) - 1);
                    if (ImGui::InputText("Name", nameBuffer, sizeof(nameBuffer)))
                        patch.MaterialName = std::string(nameBuffer);

                    const char* materialKinds[] = { "Generic", "Snow", "Skin", "Foliage" };
                    static_assert(IM_ARRAYSIZE(materialKinds) == kMaterialKindCount,
                                  "the override's Material Kind combo lost an entry");
                    if (int kind = static_cast<int>(patch.Kind); ImGui::Combo("Material Kind", &kind, materialKinds, IM_ARRAYSIZE(materialKinds)))
                        patch.Kind = static_cast<MaterialKind>(kind);

                    // The skin profile slot: same drag-drop contract as the
                    // MaterialComponent inspector (type-checked after import).
                    const std::string profileLabel = patch.SkinProfile != 0
                                                         ? "Skin Profile: " + std::to_string(static_cast<u64>(patch.SkinProfile))
                                                         : "Skin Profile: <none — drag a .oloskin here>";
                    ImGui::Button(profileLabel.c_str(), ImVec2(-1.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                AssetHandle handle = assetManager->ImportAsset(assetPath);
                                if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::SkinProfile)
                                {
                                    patch.SkinProfile = handle;
                                }
                                else if (handle != 0)
                                {
                                    OLO_WARN("Drag-dropped asset is not a SkinProfile (type: {0})",
                                             AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                                }
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (patch.SkinProfile != 0 && ImGui::SmallButton("Clear##OverrideSkinProfile"))
                        patch.SkinProfile = 0;
                    if (patch.Kind != MaterialKind::Skin && patch.SkinProfile != 0)
                        ImGui::TextDisabled("The profile is only read by a Skin material.");

                    ImGui::DragFloat("Thickness Factor (m)", &patch.ThicknessFactor, 0.0005f, 0.0f, 1.0f, "%.4f");
                    ImGui::SameLine();
                    ImGui::TextDisabled("= %.2f mm", static_cast<f64>(patch.ThicknessFactor * 1000.0f));

                    ImGui::Checkbox("Override Base Colour", &patch.OverrideBaseColor);
                    if (patch.OverrideBaseColor)
                        ImGui::ColorEdit4("Base Colour", glm::value_ptr(patch.BaseColor));
                    ImGui::Checkbox("Override Roughness", &patch.OverrideRoughness);
                    if (patch.OverrideRoughness)
                        ImGui::SliderFloat("Roughness", &patch.Roughness, 0.0f, 1.0f);
                    ImGui::Checkbox("Override Metallic", &patch.OverrideMetallic);
                    if (patch.OverrideMetallic)
                        ImGui::SliderFloat("Metallic", &patch.Metallic, 0.0f, 1.0f);

                    const std::span<const MaterialOverride> list{ component.m_Overrides.GetData(),
                                                                  static_cast<sizet>(component.m_Overrides.Num()) };
                    const MaterialOverrideStatus status = ClassifyMaterialOverride(list, static_cast<sizet>(i), importedTable);
                    if (status == MaterialOverrideStatus::Applies)
                        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "Applies: %s.", DescribeMaterialOverrideStatus(status));
                    else
                        ImGui::TextColored(warnColor, "Inactive: %s.", DescribeMaterialOverrideStatus(status));

                    if (ImGui::SmallButton("Remove Override"))
                        removeIndex = i;
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (removeIndex >= 0)
                component.m_Overrides.RemoveAt(removeIndex);

            if (ImGui::Button("Add Override"))
                component.m_Overrides.Add(MaterialOverride{}); });

        DrawComponent<DirectionalLightComponent>("Directional Light", entity, [](auto& component)
                                                 {
            DrawVec3Control("Direction", component.m_Direction);
            ImGui::ColorEdit3("Color", glm::value_ptr(component.m_Color));
            ImGui::DragFloat("Intensity##DirectionalLight", &component.m_Intensity, 0.1f, 0.0f, 10.0f);
            ImGui::Checkbox("Cast Shadows##DirectionalLight", &component.m_CastShadows);
            ImGui::Checkbox("Ray-Traced Shadows##DirectionalLight", &component.m_RayTracedShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Opt this light into the hybrid ray-traced shadow mask (issue #1056).\n"
                                  "Needs ShadowSettings::Technique = RayTraced, the deferred path\n"
                                  "and a hardware ray-tracing device; otherwise it falls back to\n"
                                  "the shadow map, counted with a reason.");
            if (component.m_CastShadows)
            {
                ImGui::Indent();
                ImGui::DragFloat("Depth Bias##DirLight", &component.m_ShadowDepthBiasTexels, 0.05f, 0.0f, 16.0f,
                                 "%.2f texels");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Constant depth bias in shadow-map TEXELS of the cascade doing the\n"
                                      "lookup, so one number behaves the same in every cascade and at any\n"
                                      "Max Shadow Distance. 2 is the engine default; raising it far past\n"
                                      "that lifts the shadow off its caster (issue #1119).");
                ImGui::DragFloat("Normal Bias##DirLight", &component.m_ShadowNormalBias, 0.001f, 0.0f, 1.0f, "%.3f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Receiver offset along the shading normal, in world METRES. Does not\n"
                                      "scale with the cascade.");
                ImGui::DragFloat("Normal Bias in Texels##DirLight", &component.m_ShadowNormalBiasTexels, 0.05f, 0.0f, 8.0f, "%.2f texels");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("The same offset in TEXELS of the cascade doing the lookup, times the sine\n"
                                      "of the angle to the light. About 2 clears flat ground under any sun, so\n"
                                      "Depth Bias can stay near 1 and small things keep their shadow (#2215).");
                ImGui::DragFloat("Max Shadow Distance##DirLight", &component.m_MaxShadowDistance, 1.0f, 10.0f, 1000.0f);
                ImGui::DragFloat("First Cascade##DirLight", &component.m_FirstCascadeDistance, 0.5f, 0.0f, 1000.0f, "%.1f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How far the finest cascade reaches for a viewer on the ground. It grows\n"
                                      "with the camera's height above the terrain, and the other cascades follow\n"
                                      "by one factor up to Max Shadow Distance. 0: splits by the lambda below.");
                ImGui::BeginDisabled(component.m_FirstCascadeDistance > 0.0f);
                ImGui::DragFloat("Cascade Split Lambda##DirLight", &component.m_CascadeSplitLambda, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::EndDisabled();
                ImGui::Checkbox("Cascade Debug Visualization##DirLight", &component.m_CascadeDebugVisualization);
                ImGui::Unindent();
            } });

        DrawComponent<PointLightComponent>("Point Light", entity, [](auto& component)
                                           {
            ImGui::ColorEdit3("Color##PointLight", glm::value_ptr(component.m_Color));
            ImGui::DragFloat("Intensity##PointLight", &component.m_Intensity, 0.1f, 0.0f, 10.0f);
            ImGui::DragFloat("Range##PointLight", &component.m_Range, 0.1f, 0.1f, 100.0f);
            ImGui::DragFloat("Attenuation##PointLight", &component.m_Attenuation, 0.1f, 0.1f, 4.0f);
            ImGui::Checkbox("Cast Shadows##PointLight", &component.m_CastShadows);
            ImGui::Checkbox("Ray-Traced Shadows##PointLight", &component.m_RayTracedShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Opt this light into the hybrid ray-traced shadow mask (issue #1056).\n"
                                  "Needs ShadowSettings::Technique = RayTraced, the deferred path\n"
                                  "and a hardware ray-tracing device; otherwise it falls back to\n"
                                  "the shadow map, counted with a reason.");
            if (component.m_CastShadows)
            {
                ImGui::Indent();
                ImGui::DragFloat("Shadow Bias##PointLight", &component.m_ShadowBias, 0.0001f, 0.0f, 0.05f, "%.4f");
                ImGui::DragFloat("Normal Bias##PointLight", &component.m_ShadowNormalBias, 0.001f, 0.0f, 0.1f, "%.3f");
                ImGui::Unindent();
            } });

        DrawComponent<SpotLightComponent>("Spot Light", entity, [](auto& component)
                                          {
            DrawVec3Control("Direction##SpotLight", component.m_Direction);
            ImGui::ColorEdit3("Color##SpotLight", glm::value_ptr(component.m_Color));
            ImGui::DragFloat("Intensity##SpotLight", &component.m_Intensity, 0.1f, 0.0f, 10.0f);
            ImGui::DragFloat("Range##SpotLight", &component.m_Range, 0.1f, 0.1f, 100.0f);
            ImGui::DragFloat("Inner Cutoff##SpotLight", &component.m_InnerCutoff, 0.1f, 0.0f, 90.0f);
            ImGui::DragFloat("Outer Cutoff##SpotLight", &component.m_OuterCutoff, 0.1f, 0.0f, 90.0f);
            ImGui::DragFloat("Attenuation##SpotLight", &component.m_Attenuation, 0.1f, 0.1f, 4.0f);
            ImGui::Checkbox("Cast Shadows##SpotLight", &component.m_CastShadows);
            ImGui::Checkbox("Ray-Traced Shadows##SpotLight", &component.m_RayTracedShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Opt this light into the hybrid ray-traced shadow mask (issue #1056).\n"
                                  "Needs ShadowSettings::Technique = RayTraced, the deferred path\n"
                                  "and a hardware ray-tracing device; otherwise it falls back to\n"
                                  "the shadow map, counted with a reason.");
            if (component.m_CastShadows)
            {
                ImGui::Indent();
                ImGui::DragFloat("Shadow Bias##SpotLight", &component.m_ShadowBias, 0.0001f, 0.0f, 0.05f, "%.4f");
                ImGui::DragFloat("Normal Bias##SpotLight", &component.m_ShadowNormalBias, 0.001f, 0.0f, 0.1f, "%.3f");
                ImGui::Unindent();
            } });

        DrawComponent<SphereAreaLightComponent>("Sphere Area Light", entity, [](auto& component)
                                                {
            ImGui::ColorEdit3("Color##SphereArea", glm::value_ptr(component.m_Color));
            ImGui::DragFloat("Intensity##SphereArea", &component.m_Intensity, 0.1f, 0.0f, 10.0f);
            ImGui::DragFloat("Radius##SphereArea", &component.m_Radius, 0.01f, 0.0f, 10.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Physical emitter radius. 0 collapses to a point light.");
            ImGui::DragFloat("Range##SphereArea", &component.m_Range, 0.1f, 0.0f, 100.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Falloff distance (lighting contribution clamps to zero beyond).");
            ImGui::Checkbox("Cast Shadows##SphereArea", &component.m_CastShadows);
            ImGui::Checkbox("Ray-Traced Shadows##SphereArea", &component.m_RayTracedShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Opt this light into the hybrid ray-traced shadow mask (issue #1056).\n"
                                  "Needs ShadowSettings::Technique = RayTraced, the deferred path\n"
                                  "and a hardware ray-tracing device; otherwise it falls back to\n"
                                  "the shadow map, counted with a reason.");
            if (component.m_CastShadows)
            {
                ImGui::Indent();
                ImGui::TextColored(ImVec4(0.8f, 0.7f, 0.3f, 1.0f),
                                   "Note: soft shadows from area lights are not implemented yet.");
                ImGui::Unindent();
            } });

        DrawComponent<ProceduralSkyComponent>("Procedural Sky", entity, [&entity](auto& component)
                                              {
            // Sun direction: edit as a normalised vec3 plus a "copy from
            // directional light" affordance so authoring matches DCC tools.
            glm::vec3 dir = component.m_SunDirection;
            if (ImGui::DragFloat3("Sun Direction##ProcSky", glm::value_ptr(dir), 0.01f, -1.0f, 1.0f))
            {
                component.m_SunDirection = dir;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Toward-sun unit vector (world space), re-normalised before use. Not used while a Time Of Day component runs the sky.");

            // Quick presets — useful for previewing time-of-day without manual
            // direction tweaking. (Scenes with a TimeOfDayComponent get their sun
            // direction driven by TimeOfDaySystem instead.)
            if (ImGui::Button("Noon"))
            {
                component.m_SunDirection = glm::vec3(0.0f, 1.0f, 0.0f);
            }
            ImGui::SameLine();
            if (ImGui::Button("Mid-Morning"))
            {
                component.m_SunDirection = glm::normalize(glm::vec3(0.3f, 0.7f, 0.4f));
            }
            ImGui::SameLine();
            if (ImGui::Button("Sunset"))
            {
                component.m_SunDirection = glm::normalize(glm::vec3(0.95f, 0.15f, 0.25f));
            }

            ImGui::DragFloat("Turbidity##ProcSky", &component.m_Turbidity, 0.05f, 1.0f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Haze in the air. 1 = none at all, 2.2 = a clear winter day in the Alps, 2.5 = a clear day, 6 = hazy, 10 = thick haze.\nThe weather adds to it.");

            ImGui::DragFloat("Sun Strength##ProcSky", &component.m_SunStrength, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The sun's light above the air; the sky's brightness goes with it. About 1.25 times the intensity of the\ndirectional light that stands for this sun. With a Time Of Day component, its Sun Strength is used instead.");
            ImGui::SliderFloat("Ground Brightness##ProcSky", &component.m_GroundBrightness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The share of its light the land around throws back into the sky: 0.2 meadow and forest, 0.6 and more under snow.");
            ImGui::DragFloat("Altitude##ProcSky", &component.m_AltitudeMetres, 10.0f, -500.0f, 12000.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The height above the sea of the world's y = 0. The sky is darker and bluer high up.");

            ImGui::Checkbox("Show Sun Disk##ProcSky", &component.m_ShowSunDisk);
            if (component.m_ShowSunDisk)
            {
                ImGui::Indent();
                ImGui::DragFloat("Sun Disk Brightness##ProcSky", &component.m_SunIntensity, 0.01f, 0.0f, 10.0f);
                ImGui::DragFloat("Sun Disk Size##ProcSky", &component.m_SunDiskSize, 0.05f, 0.1f, 10.0f);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Multiplier on the nominal solar angular radius (~0.27 deg).");
                ImGui::Unindent();
            }

            ImGui::Separator();
            ImGui::Checkbox("Enable Skybox##ProcSky", &component.m_EnableSkybox);
            ImGui::Checkbox("Enable IBL##ProcSky", &component.m_EnableIBL);
            if (component.m_EnableIBL)
            {
                ImGui::Indent();
                ImGui::DragFloat("IBL Intensity##ProcSky", &component.m_IBLIntensity, 0.01f, 0.0f, 5.0f);
                ImGui::Unindent();
            }

            // Resolution: ints in steps the cubemap pipeline likes.
            int res = static_cast<int>(component.m_CubemapResolution);
            const int kSteps[] = { 64, 128, 256, 512, 1024 };
            int currentIdx = 2;
            for (int i = 0; i < IM_ARRAYSIZE(kSteps); ++i)
            {
                if (res <= kSteps[i]) { currentIdx = i; break; }
            }
            if (ImGui::Combo("Cubemap Resolution##ProcSky", &currentIdx, "64\0""128\0""256\0""512\0""1024\0\0"))
            {
                component.m_CubemapResolution = static_cast<u32>(kSteps[currentIdx]);
                component.m_LastBakeHash = 0; // force rebake at the new resolution
                component.m_EnvironmentMap.Reset();
            }

            ImGui::Separator();
            if (ImGui::Button("Force Rebake##ProcSky"))
            {
                component.m_LastBakeHash = 0;
                component.m_EnvironmentMap.Reset();
            }
            ImGui::SameLine();
            if (component.m_EnvironmentMap)
            {
                ImGui::TextColored(ImVec4(0.6f, 0.85f, 0.6f, 1.0f), "Baked");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.85f, 0.6f, 0.6f, 1.0f), "Not yet baked");
            } });

        DrawComponent<StarNestSkyComponent>("Star Nest Sky", entity, [](auto& component)
                                            {
            ImGui::DragFloat3("Offset##StarNest", glm::value_ptr(component.m_Offset), 0.02f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Virtual camera position inside the nebula field. Moving it gives a completely different cloud.");

            ImGui::DragFloat("Rotation XZ##StarNest", &component.m_Rotation1, 0.01f);
            ImGui::DragFloat("Rotation XY##StarNest", &component.m_Rotation2, 0.01f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Whole-sky rotation angles (radians).");

            ImGui::Separator();
            ImGui::DragFloat("Formuparam##StarNest", &component.m_Formuparam, 0.005f, 0.0f, 2.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Fold constant in p = abs(p)/dot(p,p) - formuparam. Small changes reshape the whole nebula.");
            ImGui::DragFloat("Step Size##StarNest", &component.m_StepSize, 0.005f, 0.001f, 1.0f, "%.3f");
            ImGui::DragFloat("Tile##StarNest", &component.m_Tile, 0.01f, 0.01f, 4.0f, "%.3f");
            ImGui::DragFloat("Brightness##StarNest", &component.m_Brightness, 0.0001f, 0.0f, 1.0f, "%.4f");
            ImGui::DragFloat("Dark Matter##StarNest", &component.m_DarkMatter, 0.01f, 0.0f, 5.0f, "%.3f");
            ImGui::DragFloat("Distance Fading##StarNest", &component.m_DistFading, 0.01f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat("Saturation##StarNest", &component.m_Saturation, 0.01f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat("Intensity##StarNest", &component.m_Intensity, 0.05f, 0.0f, 100.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Overall brightness multiplier; drives how strongly the nebula lights and reflects off surfaces.");

            int iterations = component.m_Iterations;
            if (ImGui::DragInt("Iterations##StarNest", &iterations, 1.0f, 1, 40))
                component.m_Iterations = std::clamp(iterations, 1, 40);
            int volSteps = component.m_VolSteps;
            if (ImGui::DragInt("Volume Steps##StarNest", &volSteps, 1.0f, 1, 40))
                component.m_VolSteps = std::clamp(volSteps, 1, 40);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("More steps = deeper, smoother nebula but slower bake (both capped at 40).");

            ImGui::Separator();
            ImGui::Checkbox("Enable Skybox##StarNest", &component.m_EnableSkybox);
            ImGui::Checkbox("Enable IBL##StarNest", &component.m_EnableIBL);
            if (component.m_EnableIBL)
            {
                ImGui::Indent();
                ImGui::DragFloat("IBL Intensity##StarNest", &component.m_IBLIntensity, 0.01f, 0.0f, 5.0f);
                ImGui::Unindent();
            }

            // Resolution: ints in steps the cubemap pipeline likes.
            int res = static_cast<int>(component.m_CubemapResolution);
            const int kSteps[] = { 64, 128, 256, 512, 1024 };
            int currentIdx = 2;
            for (int i = 0; i < IM_ARRAYSIZE(kSteps); ++i)
            {
                if (res <= kSteps[i]) { currentIdx = i; break; }
            }
            if (ImGui::Combo("Cubemap Resolution##StarNest", &currentIdx, "64\0""128\0""256\0""512\0""1024\0\0"))
            {
                component.m_CubemapResolution = static_cast<u32>(kSteps[currentIdx]);
                component.m_LastBakeHash = 0; // force rebake at the new resolution
                component.m_EnvironmentMap.Reset();
            }

            ImGui::Separator();
            if (ImGui::Button("Force Rebake##StarNest"))
            {
                component.m_LastBakeHash = 0;
                component.m_EnvironmentMap.Reset();
            }
            ImGui::SameLine();
            if (component.m_EnvironmentMap)
            {
                ImGui::TextColored(ImVec4(0.6f, 0.85f, 0.6f, 1.0f), "Baked");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.85f, 0.6f, 0.6f, 1.0f), "Not yet baked");
            } });

        DrawComponent<TimeOfDayComponent>("Time Of Day", entity, [](auto& component)
                                          {
            ImGui::Checkbox("Enabled##TimeOfDay", &component.m_Enabled);

            // The time scrubber: TimeOfDaySystem applies the ephemeris on editor
            // ticks too, so scrubbing this in edit mode moves the sun live.
            ImGui::SliderFloat("Time Of Day##TimeOfDay", &component.m_TimeOfDayHours, 0.0f, 24.0f, "%.2f h");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Wall-clock game time. Scrub to move the sun live in edit mode.");

            ImGui::SliderInt("Day Of Year##TimeOfDay", &component.m_DayOfYear, 1, 365);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("1 = Jan 1; 172 = ~June solstice.");
            ImGui::DragFloat("Latitude##TimeOfDay", &component.m_LatitudeDegrees, 0.5f, -90.0f, 90.0f, "%.1f deg");
            ImGui::DragFloat("Day Length##TimeOfDay", &component.m_DayLengthMinutes, 1.0f, 0.1f, 10080.0f, "%.1f min");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Real minutes one full 24h game day takes.");
            ImGui::DragFloat("Time Scale##TimeOfDay", &component.m_TimeScale, 0.5f, 0.0f, 1000.0f, "%.1f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Extra multiplier on clock advance.");
            ImGui::Checkbox("Paused##TimeOfDay", &component.m_Paused);
            ImGui::Checkbox("Advance In Edit Mode##TimeOfDay", &component.m_AdvanceInEditMode);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Advance the clock during editor (non-play) ticks too. Off by default so scenes\ndon't drift while being authored; scrubbing the slider always works.");
            ImGui::DragFloat("North Offset##TimeOfDay", &component.m_NorthOffsetDegrees, 1.0f, -360.0f, 360.0f, "%.1f deg");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Rotates the ephemeris frame around +Y. 0 = north along +Z (sun rises toward +X).");

            ImGui::SeparatorText("Lighting");
            ImGui::DragFloat("Sun Strength##TimeOfDay", &component.m_SunIntensityMax, 0.05f, 0.0f, 100.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The sun's light above the air. About four fifths of it reach the ground at noon and less in the evening;\nthe sky, the fog and the clouds are lit by the rest, so they always fit.");
            ImGui::DragFloat("Moon Intensity Max##TimeOfDay", &component.m_MoonIntensityMax, 0.005f, 0.0f, 10.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Directional-light intensity under a full moon.");
            ImGui::SliderFloat("Moon Phase##TimeOfDay", &component.m_MoonPhase, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Synodic fraction: 0 = new, 0.5 = full, 1 = new again.");

            ImGui::SeparatorText("Night Sky");
            ImGui::DragFloat("Night Brightness##TimeOfDay", &component.m_SkyExposureNight, 0.005f, 0.0f, 10.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Brightness of the whole night sky. Far above a real one's, so that stars read.");
            ImGui::DragFloat("Star Intensity##TimeOfDay", &component.m_StarIntensity, 0.01f, 0.0f, 8.0f, "%.2f");
            ImGui::DragFloat("Moon Disk Size##TimeOfDay", &component.m_MoonDiskSize, 0.05f, 0.1f, 10.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Multiplier on the nominal lunar angular radius.");
            ImGui::DragFloat("Rebake Quantum##TimeOfDay", &component.m_RebakeQuantumGameMinutes, 0.25f, 0.25f, 240.0f, "%.2f game min");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The least game time between two bakes of the ambient light; the frame blends between them.\nThe sky's picture is painted again whenever it has changed visibly.");

            ImGui::Separator();
            ImGui::Text("Sun elevation: %.1f deg  (%s)", component.m_SunElevationDegrees, component.m_IsNight ? "night" : "day"); });

        DrawComponent<WeatherStateComponent>("Weather Director", entity, [](auto& component)
                                             {
            ImGui::Checkbox("Enabled##Weather", &component.m_Enabled);

            const char* stateNames[] = { "Clear", "Overcast", "Rain", "Storm", "Snow", "Fog Bank" };
            if (int target = static_cast<int>(component.m_TargetState); ImGui::Combo("Target State##Weather", &target, stateNames, IM_ARRAYSIZE(stateNames)))
                component.m_TargetState = static_cast<WeatherStateId>(target);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Changing the target starts a transition automatically — WeatherSystem detects target edits.");

            ImGui::DragFloat("Transition Duration##Weather", &component.m_TransitionDuration, 0.5f, 0.0f, 600.0f, "%.1f s");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Seconds for a full cross-blend between states.");
            ImGui::DragFloat("Wetness Rise Rate##Weather", &component.m_WetnessRiseRate, 0.01f, 0.0f, 10.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("1/s toward the state's wetness target while precipitation falls.");
            ImGui::DragFloat("Wetness Dry Rate##Weather", &component.m_WetnessDryRate, 0.01f, 0.0f, 10.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("1/s toward dry once precipitation stops.");

            const int currentIdx = std::clamp(static_cast<int>(component.m_CurrentState), 0, IM_ARRAYSIZE(stateNames) - 1);
            ImGui::Text("Current: %s  transition: %.0f%%  wetness: %.2f", stateNames[currentIdx], component.m_TransitionProgress * 100.0f, component.m_Wetness);

            ImGui::SeparatorText("Presets");
            auto drawPreset = [](const char* label, WeatherPreset& p, WeatherStateId id)
            {
                if (!ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_None))
                    return;

                ImGui::SliderFloat("Cloud Coverage", &p.CloudCoverage, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Cloud Density", &p.CloudDensity, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Cloud Type Blend", &p.CloudTypeBlend, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("0 = flat stratus, 1 = towering cumulus.");
                ImGui::SliderFloat("Cloud Wetness", &p.CloudWetness, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Darkens cloud bases (rain-laden look).");

                ImGui::Checkbox("Fog Enabled", &p.FogEnabled);
                ImGui::DragFloat("Fog Density", &p.FogDensity, 0.0005f, 0.0f, 10.0f, "%.4f");
                ImGui::ColorEdit3("Fog Color", glm::value_ptr(p.FogColor));
                ImGui::DragFloat("Fog Height Falloff", &p.FogHeightFalloff, 0.005f, 0.0f, 10.0f, "%.3f");
                ImGui::DragFloat("Fog Max Opacity", &p.FogMaxOpacity, 0.01f, 0.0f, 1.0f, "%.2f");

                ImGui::DragFloat("Wind Speed", &p.WindSpeed, 0.1f, 0.0f, 200.0f, "%.1f m/s");
                ImGui::SliderFloat("Wind Gust Strength", &p.WindGustStrength, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Wind Turbulence", &p.WindTurbulence, 0.01f, 0.0f, 10.0f, "%.2f");

                ImGui::Checkbox("Precipitation Enabled", &p.PrecipitationEnabled);
                const char* precipKinds[] = { "Snow", "Rain", "Hail", "Sleet" };
                if (int kind = static_cast<int>(p.PrecipitationKind); ImGui::Combo("Precipitation Kind", &kind, precipKinds, IM_ARRAYSIZE(precipKinds)))
                    p.PrecipitationKind = static_cast<WeatherPrecipitationType>(kind);
                ImGui::SliderFloat("Precipitation Intensity", &p.PrecipitationIntensity, 0.0f, 1.0f, "%.2f");

                ImGui::Checkbox("Snow Accumulation", &p.SnowAccumulationEnabled);
                ImGui::DragFloat("Accumulation Rate", &p.SnowAccumulationRate, 0.0005f, 0.0f, 10.0f, "%.4f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("m/s of settled snow while snowing.");

                ImGui::SliderFloat("Sun Dimming", &p.SunDimming, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("The share of the sun the clouds keep from the ground, beyond the per-pixel cloud shadow.\nThe same share of the blue sky goes behind them, and the light they let through comes from everywhere.");
                ImGui::SliderFloat("Haze", &p.Haze, 0.0f, 10.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How much haze the air holds, over the sky's own (Procedural Sky, Turbidity).");
                ImGui::SliderFloat("Wetness Target", &p.WetnessTarget, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Surface wetness this state drives toward.");

                if (ImGui::SmallButton("Reset To Defaults"))
                    p = MakeDefaultWeatherPreset(id);

                ImGui::TreePop();
            };

            drawPreset("Clear##WeatherPreset", component.m_PresetClear, WeatherStateId::Clear);
            drawPreset("Overcast##WeatherPreset", component.m_PresetOvercast, WeatherStateId::Overcast);
            drawPreset("Rain##WeatherPreset", component.m_PresetRain, WeatherStateId::Rain);
            drawPreset("Storm##WeatherPreset", component.m_PresetStorm, WeatherStateId::Storm);
            drawPreset("Snow##WeatherPreset", component.m_PresetSnow, WeatherStateId::Snow);
            drawPreset("Fog Bank##WeatherPreset", component.m_PresetFogBank, WeatherStateId::FogBank); });

        DrawComponent<CloudscapeComponent>("Volumetric Cloudscape", entity, [](auto& component)
                                           {
            ImGui::Checkbox("Enabled##Cloudscape", &component.m_Enabled);

            ImGui::SeparatorText("Layer");
            ImGui::DragFloat("Layer Bottom##Cloudscape", &component.m_LayerBottom, 10.0f, 0.0f, 20000.0f, "%.0f m");
            ImGui::DragFloat("Layer Top##Cloudscape", &component.m_LayerTop, 10.0f, 100.0f, 30000.0f, "%.0f m");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The system enforces Layer Top > Layer Bottom at use.");

            ImGui::SeparatorText("Field Shaping");
            ImGui::TextDisabled("Coverage/type/wetness are driven by the Weather Director when one is enabled in the scene.");
            ImGui::SliderFloat("Coverage##Cloudscape", &component.m_Coverage, 0.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Density##Cloudscape", &component.m_Density, 0.0f, 4.0f, "%.2f");
            ImGui::SliderFloat("Type Blend##Cloudscape", &component.m_TypeBlend, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("0 = stratus, 1 = cumulus.");
            ImGui::SliderFloat("Erosion Strength##Cloudscape", &component.m_ErosionStrength, 0.0f, 1.0f, "%.2f");
            ImGui::DragFloat("Wind Animation Scale##Cloudscape", &component.m_WindAnimationScale, 0.05f, 0.0f, 8.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Multiplies the WindSystem field's advection.");

            ImGui::SeparatorText("Weather Map");
            // Weather-map texture slot (same generic CONTENT_BROWSER_ITEM +
            // type-filter idiom as AudioSoundGraph / VirtualMesh).
            std::string weatherMapLabel = component.m_WeatherMapHandle != 0
                ? "Weather Map: " + std::to_string(static_cast<u64>(component.m_WeatherMapHandle))
                : "Weather Map: Procedural";
            ImGui::Button(weatherMapLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("RGBA8 2D texture: R = coverage, G = type, B = wetness. Drag a texture asset here;\nProcedural = generate from the noise stack.");
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::Texture2D)
                        {
                            component.m_WeatherMapHandle = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a Texture2D (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.m_WeatherMapHandle != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##CloudWeatherMap"))
                    component.m_WeatherMapHandle = 0;
            }
            ImGui::DragFloat("Weather Map Scale##Cloudscape", &component.m_WeatherMapScaleKm, 0.5f, 1.0f, 200.0f, "%.1f km");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("World extent one texture repeat covers.");

            ImGui::SeparatorText("Raymarch Quality");
            ImGui::SliderInt("Max Steps##Cloudscape", &component.m_MaxSteps, 16, 128);
            ImGui::SliderInt("Light Steps##Cloudscape", &component.m_LightSteps, 2, 12);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Cone samples toward the sun per march step.");

            ImGui::SeparatorText("Lighting");
            ImGui::DragFloat("Sun Light Scale##Cloudscape", &component.m_SunLightScale, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::DragFloat("Ambient Scale##Cloudscape", &component.m_AmbientScale, 0.01f, 0.0f, 10.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Scales the sky-IBL ambient term.");
            ImGui::SliderFloat("Multi-Scatter##Cloudscape", &component.m_MultiScatterStrength, 0.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Phase G##Cloudscape", &component.m_PhaseG, 0.0f, 0.95f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Henyey-Greenstein anisotropy (forward lobe).");
            ImGui::DragFloat("Powder Strength##Cloudscape", &component.m_PowderStrength, 0.01f, 0.0f, 2.0f, "%.2f");

            ImGui::SeparatorText("Ground Shadows");
            ImGui::Checkbox("Cast Cloud Shadows##Cloudscape", &component.m_CastCloudShadows);
            if (component.m_CastCloudShadows)
            {
                ImGui::Indent();
                ImGui::SliderFloat("Shadow Strength##Cloudscape", &component.m_ShadowStrength, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Shadow World Size##Cloudscape", &component.m_ShadowMapWorldSize, 50.0f, 500.0f, 50000.0f, "%.0f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("World extent the transmittance map covers, centered on the camera.");
                ImGui::Unindent();
            }

            ImGui::SeparatorText("Volumetric Self-Shadowing");
            ImGui::Checkbox("Self-Shadow##Cloudscape", &component.m_VolumetricSelfShadow);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Darkens the clouds' OWN undersides (issue #723).\n"
                                  "The ground shadows above darken the scene BENEATH the clouds;\n"
                                  "this darkens the deck's interior, which the raymarch's 1400 m\n"
                                  "light cone cannot reach on its own.");
            if (component.m_VolumetricSelfShadow)
            {
                ImGui::Indent();
                ImGui::SliderFloat("Self-Shadow Strength##Cloudscape", &component.m_VolumetricSelfShadowStrength, 0.0f, 1.0f, "%.2f");
                ImGui::DragFloat("Self-Shadow Extent##Cloudscape", &component.m_VolumetricSelfShadowExtent, 100.0f, 1000.0f, 60000.0f, "%.0f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("World extent of the shadow volume's camera-centered window.\n"
                                      "At a low sun the light path leaves the window sideways long\n"
                                      "before it leaves vertically, so this wants to be generous.");
                ImGui::Unindent();
            }

            ImGui::SeparatorText("Temporal & IBL");
            ImGui::SliderFloat("Temporal Blend##Cloudscape", &component.m_TemporalBlend, 0.0f, 0.98f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Reprojection history feedback; 0 = fresh every frame.");
            ImGui::Checkbox("Affect IBL##Cloudscape", &component.m_AffectIBL);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Bakes a cheap cloud tint into the sky cubemap so IBL/reflections see clouds."); });

        DrawComponent<EnvironmentMapComponent>("Environment Map", entity, [](auto& component)
                                               {
            // Mode toggle
            ImGui::Checkbox("Use Cubemap Folder", &component.m_IsCubemapFolder);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("If enabled, specify a folder path containing:\nright.jpg, left.jpg, top.jpg, bottom.jpg, front.jpg, back.jpg\n\nIf disabled, specify an HDR/EXR equirectangular file.");
            }

            // Current environment map display
            if (!component.m_FilePath.empty())
            {
                auto lastSlash = component.m_FilePath.find_last_of("/\\");
                std::string displayName = (lastSlash != std::string::npos)
                    ? component.m_FilePath.substr(lastSlash + 1)
                    : component.m_FilePath;
                ImGui::Text("%s: %s", component.m_IsCubemapFolder ? "Folder" : "File", displayName.c_str());
            }
            else
            {
                ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "No environment map loaded");
            }

            // Path input (editable)
            char pathBuffer[512];
            std::strncpy(pathBuffer, component.m_FilePath.c_str(), sizeof(pathBuffer) - 1);
            pathBuffer[sizeof(pathBuffer) - 1] = '\0';
            if (ImGui::InputText("Path##EnvMapPath", pathBuffer, sizeof(pathBuffer)))
            {
                component.m_FilePath = pathBuffer;
                component.m_EnvironmentMap = nullptr;  // Force reload
            }

            // Browse button (for HDR files only; for cubemap folders, user types path)
            if (!component.m_IsCubemapFolder)
            {
                if (ImGui::Button("Browse HDR...##EnvMap"))
                {
                    std::string filepath = FileDialogs::OpenFile(
                        "HDR Images (*.hdr;*.exr)\0*.hdr;*.exr\0"
                        "All Files (*.*)\0*.*\0");
                    if (!filepath.empty())
                    {
                        component.m_FilePath = filepath;
                        component.m_EnvironmentMap = nullptr;  // Force reload
                    }
                }
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "Example: assets/textures/Skybox");
            }

            if (!component.m_FilePath.empty())
            {
                ImGui::SameLine();
                if (ImGui::Button("Clear##EnvMap"))
                {
                    component.m_FilePath.clear();
                    component.m_EnvironmentMapAsset = 0;
                    component.m_EnvironmentMap = nullptr;
                }
            }

            ImGui::Separator();

            // Skybox settings
            ImGui::Checkbox("Enable Skybox##EnvMap", &component.m_EnableSkybox);

            if (component.m_EnableSkybox)
            {
                ImGui::DragFloat("Rotation##EnvMap", &component.m_Rotation, 1.0f, 0.0f, 360.0f, "%.1f deg");
                ImGui::DragFloat("Exposure##EnvMap", &component.m_Exposure, 0.01f, 0.1f, 10.0f);
                ImGui::DragFloat("Blur##EnvMap", &component.m_BlurAmount, 0.01f, 0.0f, 1.0f);
                ImGui::ColorEdit3("Tint##EnvMap", glm::value_ptr(component.m_Tint));
            }

            ImGui::Separator();

            // IBL settings
            ImGui::Checkbox("Enable IBL##EnvMap", &component.m_EnableIBL);

            if (component.m_EnableIBL)
            {
                ImGui::DragFloat("IBL Intensity##EnvMap", &component.m_IBLIntensity, 0.01f, 0.0f, 5.0f);

                // Diffuse generator selection. Drops the cached env map on
                // change so Scene::RenderScene3D regenerates it with the
                // freshly-selected IBLConfiguration on the next tick. The
                // IBLCache hashes UseSphericalHarmonics into its key, so
                // round-tripping between the two paths is cache-fast after
                // the first regen of each.
                if (ImGui::Checkbox("Use Spherical Harmonics (L2)##EnvMap", &component.m_UseSphericalHarmonics))
                {
                    component.m_EnvironmentMap = nullptr;
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip(
                        "Diffuse-irradiance generator:\n"
                        "  Off (default): Monte-Carlo cubemap convolution\n"
                        "                 (~1024 samples per output texel)\n"
                        "  On:            L2 spherical-harmonics projection\n"
                        "                 (9 coefficients, ~3-10x faster vs 1024-sample Monte-Carlo)\n\n"
                        "Outputs are binding/format compatible (same RGBA32F\n"
                        "irradiance cubemap at the same texture binding) — not\n"
                        "guaranteed bit-identical. SH-L2 captures the low-frequency\n"
                        "diffuse content; very sharp sky/ground transitions read\n"
                        "as slightly softer in the indirect diffuse term.");
                }
            } });

        DrawComponent<Rigidbody3DComponent>("Rigidbody 3D", entity, [entity](auto& component)
                                            {
            if (component.m_Type == BodyType3D::Dynamic && entity.GetScene()->HasSingularParentFrame(entity, false))
                ImGui::TextWrapped("Physics writeback paused: the parent transform is singular. Restore independent parent axes to resume.");
            const char* bodyTypeStrings[] = { "Static", "Dynamic", "Kinematic" };
            if (const char* currentBodyTypeString = bodyTypeStrings[static_cast<int>(component.m_Type)]; ImGui::BeginCombo("Body Type", currentBodyTypeString))
            {
                for (int i = 0; i < 3; ++i)
                {
                    const bool isSelected = currentBodyTypeString == bodyTypeStrings[i];
                    if (ImGui::Selectable(bodyTypeStrings[i], isSelected))
                    {
                        component.m_Type = static_cast<BodyType3D>(i);
                    }
                    if (isSelected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::DragFloat("Mass##Rigidbody3D", &component.m_Mass, 0.01f, 0.1f, 1000.0f);
            ImGui::DragFloat("Linear Drag##Rigidbody3D", &component.m_LinearDrag, 0.001f, 0.0f, 1.0f);
            ImGui::DragFloat("Angular Drag##Rigidbody3D", &component.m_AngularDrag, 0.001f, 0.0f, 1.0f);
            ImGui::Checkbox("Disable Gravity##Rigidbody3D", &component.m_DisableGravity);
            ImGui::Checkbox("Is Trigger##Rigidbody3D", &component.m_IsTrigger);

            // Applied once, at body creation (JoltBody::SetupCreatedBody), so these
            // are how a SCENE authors a body that is already moving when Play starts
            // — an aircraft in cruise, a car rolling into a test section. Now
            // serialized (issue #438 follow-up); they used to be runtime-only.
            ImGui::SeparatorText("Initial State (applied on Play)");
            DrawVec3Control("Initial Linear Velocity", component.m_InitialLinearVelocity);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("World-space m/s given to the body the moment it is created. Leave at zero for a body that starts at rest.");
            DrawVec3Control("Initial Angular Velocity", component.m_InitialAngularVelocity); });

        DrawComponent<BoxCollider3DComponent>("Box Collider 3D", entity, [](auto& component)
                                              {
            DrawVec3Control("Half Extents##BoxCollider3D", component.m_HalfExtents);
            DrawVec3Control("Offset##BoxCollider3D", component.m_Offset);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##BoxCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##BoxCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##BoxCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<SphereCollider3DComponent>("Sphere Collider 3D", entity, [](auto& component)
                                                 {
            ImGui::DragFloat("Radius##SphereCollider3D", &component.m_Radius, 0.01f, 0.01f, 100.0f);
            DrawVec3Control("Offset##SphereCollider3D", component.m_Offset);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##SphereCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##SphereCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##SphereCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<CapsuleCollider3DComponent>("Capsule Collider 3D", entity, [](auto& component)
                                                  {
            ImGui::DragFloat("Radius##CapsuleCollider3D", &component.m_Radius, 0.01f, 0.01f, 100.0f);
            ImGui::DragFloat("Half Height##CapsuleCollider3D", &component.m_HalfHeight, 0.01f, 0.01f, 100.0f);
            DrawVec3Control("Offset##CapsuleCollider3D", component.m_Offset);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##CapsuleCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##CapsuleCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##CapsuleCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<MeshCollider3DComponent>("Mesh Collider 3D", entity, [](auto& component)
                                               {
            ImGui::Text("Collider Asset: %s", component.m_ColliderAsset ? "Set" : "None");
            DrawVec3Control("Offset##MeshCollider3D", component.m_Offset);
            DrawVec3Control("Scale##MeshCollider3D", component.m_Scale, 1.0f);
            ImGui::Checkbox("Use Complex As Simple##MeshCollider3D", &component.m_UseComplexAsSimple);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##MeshCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##MeshCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##MeshCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<ConvexMeshCollider3DComponent>("Convex Mesh Collider 3D", entity, [](auto& component)
                                                     {
            ImGui::Text("Collider Asset: %s", component.m_ColliderAsset ? "Set" : "None");
            DrawVec3Control("Offset##ConvexMeshCollider3D", component.m_Offset);
            DrawVec3Control("Scale##ConvexMeshCollider3D", component.m_Scale, 1.0f);
            ImGui::DragFloat("Convex Radius##ConvexMeshCollider3D", &component.m_ConvexRadius, 0.01f, 0.0f, 1.0f);
            if (int maxVertices = static_cast<int>(component.m_MaxVertices); ImGui::DragInt("Max Vertices##ConvexMeshCollider3D", &maxVertices, 1, 4, 256))
                component.m_MaxVertices = static_cast<u32>(maxVertices);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##ConvexMeshCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##ConvexMeshCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##ConvexMeshCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<TriangleMeshCollider3DComponent>("Triangle Mesh Collider 3D", entity, [](auto& component)
                                                       {
            ImGui::Text("Collider Asset: %s", component.m_ColliderAsset ? "Set" : "None");
            ImGui::TextWrapped("Note: Triangle mesh colliders are always static.");
            DrawVec3Control("Offset##TriangleMeshCollider3D", component.m_Offset);
            DrawVec3Control("Scale##TriangleMeshCollider3D", component.m_Scale, 1.0f);
            if (f32 staticFriction = component.m_Material.GetStaticFriction(); ImGui::DragFloat("Static Friction##TriangleMeshCollider3D", &staticFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetStaticFriction(staticFriction);
            if (f32 dynamicFriction = component.m_Material.GetDynamicFriction(); ImGui::DragFloat("Dynamic Friction##TriangleMeshCollider3D", &dynamicFriction, 0.01f, 0.0f, 2.0f))
                component.m_Material.SetDynamicFriction(dynamicFriction);
            f32 restitution = component.m_Material.GetRestitution();
            if (ImGui::DragFloat("Restitution##TriangleMeshCollider3D", &restitution, 0.01f, 0.0f, 1.0f))
                component.m_Material.SetRestitution(restitution); });

        DrawComponent<CharacterController3DComponent>("Character Controller 3D", entity, [](auto& component)
                                                      {
            ImGui::DragFloat("Slope Limit (deg)##CharacterController3D", &component.m_SlopeLimitDeg, 1.0f, 0.0f, 90.0f);
            ImGui::DragFloat("Step Offset##CharacterController3D", &component.m_StepOffset, 0.01f, 0.0f, 2.0f);
            ImGui::DragFloat("Jump Power##CharacterController3D", &component.m_JumpPower, 0.1f, 0.0f, 50.0f);
            if (int layerID = static_cast<int>(component.m_LayerID); ImGui::DragInt("Layer ID##CharacterController3D", &layerID, 1, 0, 31))
                component.m_LayerID = static_cast<u32>(layerID);
            ImGui::Checkbox("Disable Gravity##CharacterController3D", &component.m_DisableGravity);
            ImGui::Checkbox("Control Movement In Air##CharacterController3D", &component.m_ControlMovementInAir);
            ImGui::Checkbox("Control Rotation In Air##CharacterController3D", &component.m_ControlRotationInAir); });

        DrawComponent<PhysicsJoint3DComponent>("Physics Joint 3D", entity, [this, entity](auto& component)
                                               {
            const char* jointTypeStrings[] = { "Fixed", "Point", "Distance", "Hinge", "Slider", "Cone", "SwingTwist", "SixDOF", "Pulley", "Gear", "RackAndPinion", "Path" };
            if (const char* currentJointTypeString = jointTypeStrings[static_cast<int>(component.m_Type)]; ImGui::BeginCombo("Joint Type", currentJointTypeString))
            {
                for (int i = 0; i < IM_ARRAYSIZE(jointTypeStrings); ++i)
                {
                    const bool isSelected = currentJointTypeString == jointTypeStrings[i];
                    if (ImGui::Selectable(jointTypeStrings[i], isSelected))
                        component.m_Type = static_cast<JointType3D>(i);
                    if (isSelected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            // Connected-body picker. Empty (0) means "anchor to the world".
            const u64 connected = static_cast<u64>(component.m_ConnectedEntity);
            std::string connectedLabel;
            if (connected == 0)
                connectedLabel = "(World — fixed anchor)";
            else if (auto opt = m_Context ? m_Context->TryGetEntityWithUUID(component.m_ConnectedEntity) : std::nullopt; opt)
                connectedLabel = opt->template GetComponent<TagComponent>().Tag;
            else
                connectedLabel = std::to_string(connected) + " (missing)";

            ImGui::Text("Connected Body:");
            ImGui::SameLine();
            ImGui::Button((connectedLabel + "##JointConnectedBody").c_str());
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
                {
                    UUID dropped = *static_cast<const UUID*>(payload->Data);
                    if (dropped != entity.GetUUID())
                        component.m_ConnectedEntity = dropped;
                }
                ImGui::EndDragDropTarget();
            }
            if (connected != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##JointConnectedBody"))
                    component.m_ConnectedEntity = 0;
            }

            // Whether the two connected bodies still collide. Only meaningful for
            // a body-to-body joint; a world anchor has no second body to filter.
            ImGui::Checkbox("Collide Connected##PhysicsJoint3D", &component.m_CollideConnected);
            if (connected == 0 && ImGui::IsItemHovered())
                ImGui::SetTooltip("Only applies to body-to-body joints; ignored for a world anchor.");

            DrawVec3Control("Anchor A (local)##PhysicsJoint3D", component.m_LocalAnchorA);
            DrawVec3Control("Anchor B (local)##PhysicsJoint3D", component.m_LocalAnchorB);

            // Axis drives Hinge / Slider / Cone (primary axis), the SwingTwist
            // twist axis / SixDOF frame X axis, and the Gear hinge axis /
            // RackAndPinion rack-slide axis on this body.
            if (component.m_Type == JointType3D::Hinge || component.m_Type == JointType3D::Slider || component.m_Type == JointType3D::Cone
                || component.m_Type == JointType3D::SwingTwist || component.m_Type == JointType3D::SixDOF
                || component.m_Type == JointType3D::Gear || component.m_Type == JointType3D::RackAndPinion)
                DrawVec3Control("Axis (local)##PhysicsJoint3D", component.m_Axis);

            // Motor-mode combo shared by the Hinge and Slider arms below
            // (Off / Velocity / Position). Returns true when a target field is
            // relevant — i.e. the motor is not Off.
            const auto drawMotorModeCombo = [](const char* label, JointMotorMode& mode)
            {
                const char* motorModeStrings[] = { "Off", "Velocity", "Position" };
                if (const char* current = motorModeStrings[static_cast<int>(mode)]; ImGui::BeginCombo(label, current))
                {
                    for (int i = 0; i < IM_ARRAYSIZE(motorModeStrings); ++i)
                    {
                        const bool isSelected = (current == motorModeStrings[i]);
                        if (ImGui::Selectable(motorModeStrings[i], isSelected))
                            mode = static_cast<JointMotorMode>(i);
                        if (isSelected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            };

            switch (component.m_Type)
            {
                case JointType3D::Distance:
                    ImGui::DragFloat("Min Distance##PhysicsJoint3D", &component.m_MinDistance, 0.01f, -1.0f, 10000.0f);
                    ImGui::DragFloat("Max Distance##PhysicsJoint3D", &component.m_MaxDistance, 0.01f, -1.0f, 10000.0f);
                    break;
                case JointType3D::Hinge:
                {
                    ImGui::DragFloat("Min Angle (deg)##PhysicsJoint3D", &component.m_HingeMinAngleDeg, 1.0f, -180.0f, 0.0f);
                    ImGui::DragFloat("Max Angle (deg)##PhysicsJoint3D", &component.m_HingeMaxAngleDeg, 1.0f, 0.0f, 180.0f);
                    // Powered hinge motor + friction.
                    drawMotorModeCombo("Motor Mode##HingeMotor", component.m_HingeMotorMode);
                    if (component.m_HingeMotorMode == JointMotorMode::Velocity)
                        ImGui::DragFloat("Target Velocity (deg/s)##HingeMotor", &component.m_HingeMotorTargetVelocityDeg, 1.0f, -3600.0f, 3600.0f);
                    else if (component.m_HingeMotorMode == JointMotorMode::Position)
                        ImGui::DragFloat("Target Angle (deg)##HingeMotor", &component.m_HingeMotorTargetAngleDeg, 1.0f, -360.0f, 360.0f);
                    if (component.m_HingeMotorMode != JointMotorMode::Off)
                        ImGui::DragFloat("Max Motor Torque (N\xC2\xB7m)##HingeMotor", &component.m_HingeMaxMotorTorque, 1.0f, 0.0f, 1.0e9f);
                    ImGui::DragFloat("Max Friction Torque (N\xC2\xB7m)##HingeMotor", &component.m_HingeMaxFrictionTorque, 1.0f, 0.0f, 1.0e9f);
                    // Springy (soft) limits: frequency > 0 turns the angle limits
                    // into a spring; damping ratio 1 = critical (no bounce).
                    ImGui::DragFloat("Limit Spring Frequency (Hz)##HingeSpring", &component.m_HingeLimitSpringFrequency, 0.1f, 0.0f, 120.0f);
                    if (component.m_HingeLimitSpringFrequency > 0.0f)
                        ImGui::DragFloat("Limit Spring Damping##HingeSpring", &component.m_HingeLimitSpringDamping, 0.01f, 0.0f, 10.0f);
                    break;
                }
                case JointType3D::Slider:
                {
                    ImGui::DragFloat("Min Limit##PhysicsJoint3D", &component.m_SliderMinLimit, 0.01f, -10000.0f, 10000.0f);
                    ImGui::DragFloat("Max Limit##PhysicsJoint3D", &component.m_SliderMaxLimit, 0.01f, -10000.0f, 10000.0f);
                    // Powered slider motor + friction.
                    drawMotorModeCombo("Motor Mode##SliderMotor", component.m_SliderMotorMode);
                    if (component.m_SliderMotorMode == JointMotorMode::Velocity)
                        ImGui::DragFloat("Target Velocity (m/s)##SliderMotor", &component.m_SliderMotorTargetVelocity, 0.01f, -1000.0f, 1000.0f);
                    else if (component.m_SliderMotorMode == JointMotorMode::Position)
                        ImGui::DragFloat("Target Position (m)##SliderMotor", &component.m_SliderMotorTargetPosition, 0.01f, -10000.0f, 10000.0f);
                    if (component.m_SliderMotorMode != JointMotorMode::Off)
                        ImGui::DragFloat("Max Motor Force (N)##SliderMotor", &component.m_SliderMaxMotorForce, 1.0f, 0.0f, 1.0e9f);
                    ImGui::DragFloat("Max Friction Force (N)##SliderMotor", &component.m_SliderMaxFrictionForce, 1.0f, 0.0f, 1.0e9f);
                    // Springy (soft) limits — same shape as the hinge.
                    ImGui::DragFloat("Limit Spring Frequency (Hz)##SliderSpring", &component.m_SliderLimitSpringFrequency, 0.1f, 0.0f, 120.0f);
                    if (component.m_SliderLimitSpringFrequency > 0.0f)
                        ImGui::DragFloat("Limit Spring Damping##SliderSpring", &component.m_SliderLimitSpringDamping, 0.01f, 0.0f, 10.0f);
                    break;
                }
                case JointType3D::Cone:
                    ImGui::DragFloat("Cone Half-Angle (deg)##PhysicsJoint3D", &component.m_ConeHalfAngleDeg, 1.0f, 0.0f, 180.0f);
                    break;
                case JointType3D::SwingTwist:
                {
                    // Ragdoll swing cone (two half-angles) + twist range about the axis.
                    ImGui::DragFloat("Swing Normal Half-Angle (deg)##PhysicsJoint3D", &component.m_SwingNormalHalfAngleDeg, 1.0f, 0.0f, 180.0f);
                    ImGui::DragFloat("Swing Plane Half-Angle (deg)##PhysicsJoint3D", &component.m_SwingPlaneHalfAngleDeg, 1.0f, 0.0f, 180.0f);
                    ImGui::DragFloat("Twist Min Angle (deg)##PhysicsJoint3D", &component.m_TwistMinAngleDeg, 1.0f, -180.0f, 180.0f);
                    ImGui::DragFloat("Twist Max Angle (deg)##PhysicsJoint3D", &component.m_TwistMaxAngleDeg, 1.0f, -180.0f, 180.0f);
                    break;
                }
                case JointType3D::SixDOF:
                {
                    // Per-axis mode combo (Locked / Limited / Free), shared by all
                    // six DOF. Only Limited axes use the matching min/max below.
                    const auto drawAxisModeCombo = [](const char* label, JointAxisMode& mode)
                    {
                        const char* axisModeStrings[] = { "Locked", "Limited", "Free" };
                        if (const char* current = axisModeStrings[static_cast<int>(mode)]; ImGui::BeginCombo(label, current))
                        {
                            for (int i = 0; i < IM_ARRAYSIZE(axisModeStrings); ++i)
                            {
                                const bool isSelected = (current == axisModeStrings[i]);
                                if (ImGui::Selectable(axisModeStrings[i], isSelected))
                                    mode = static_cast<JointAxisMode>(i);
                                if (isSelected)
                                    ImGui::SetItemDefaultFocus();
                            }
                            ImGui::EndCombo();
                        }
                    };

                    ImGui::TextDisabled("Translation DOF");
                    drawAxisModeCombo("Translation X##SixDOF", component.m_SixDOFTransXMode);
                    drawAxisModeCombo("Translation Y##SixDOF", component.m_SixDOFTransYMode);
                    drawAxisModeCombo("Translation Z##SixDOF", component.m_SixDOFTransZMode);
                    DrawVec3Control("Translation Min (m)##SixDOF", component.m_SixDOFTranslationMin);
                    DrawVec3Control("Translation Max (m)##SixDOF", component.m_SixDOFTranslationMax);

                    ImGui::TextDisabled("Rotation DOF");
                    drawAxisModeCombo("Rotation X##SixDOF", component.m_SixDOFRotXMode);
                    drawAxisModeCombo("Rotation Y##SixDOF", component.m_SixDOFRotYMode);
                    drawAxisModeCombo("Rotation Z##SixDOF", component.m_SixDOFRotZMode);
                    DrawVec3Control("Rotation Min (deg)##SixDOF", component.m_SixDOFRotationMinDeg);
                    DrawVec3Control("Rotation Max (deg)##SixDOF", component.m_SixDOFRotationMaxDeg);
                    break;
                }
                case JointType3D::Pulley:
                {
                    // Two bodies suspended over two fixed WORLD-space points; the
                    // constraint keeps Length(A→FixedA) + Ratio·Length(B→FixedB)
                    // within [Min, Max]. A negative length is "auto" (the length
                    // at play start) — default Max -1 makes a rope (contract only).
                    DrawVec3Control("Fixed Point A (world)##PhysicsJoint3D", component.m_PulleyFixedPointA);
                    DrawVec3Control("Fixed Point B (world)##PhysicsJoint3D", component.m_PulleyFixedPointB);
                    ImGui::DragFloat("Ratio##PulleyJoint", &component.m_PulleyRatio, 0.01f, 0.0f, 1.0e9f);
                    ImGui::DragFloat("Min Length##PulleyJoint", &component.m_PulleyMinLength, 0.01f, -1.0f, 1.0e9f);
                    ImGui::DragFloat("Max Length (-1 = auto)##PulleyJoint", &component.m_PulleyMaxLength, 0.01f, -1.0f, 1.0e9f);
                    break;
                }
                case JointType3D::Gear:
                {
                    // Couples this body's rotation about its Axis to the connected
                    // body's rotation about its Connected Axis, by Ratio. Both
                    // bodies must already be hinged (separate Hinge joints).
                    if (connected == 0)
                        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Gear needs a connected body.");
                    DrawVec3Control("Connected Axis (local)##PhysicsJoint3D", component.m_ConnectedAxis);
                    ImGui::DragFloat("Ratio##GearJoint", &component.m_GearRatio, 0.01f, -1.0e9f, 1.0e9f);
                    break;
                }
                case JointType3D::RackAndPinion:
                {
                    // The CONNECTED body is the pinion (rotates about its Connected
                    // Axis); THIS body is the rack (slides along its Axis). Needs a
                    // companion Hinge on the pinion + Slider on the rack.
                    if (connected == 0)
                        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Rack & Pinion needs a connected body (the pinion).");
                    DrawVec3Control("Pinion Axis (connected, local)##PhysicsJoint3D", component.m_ConnectedAxis);
                    ImGui::DragFloat("Ratio##RackPinionJoint", &component.m_GearRatio, 0.01f, -1.0e9f, 1.0e9f);
                    break;
                }
                case JointType3D::Path:
                {
                    // This body follows a Hermite path defined relative to the
                    // connected body (world space for a world anchor), with the
                    // path origin at Anchor B. Author the control points below;
                    // >= 2 are required for the constraint to build.
                    ImGui::TextDisabled("Path Points (local to connected body / world)");
                    int removeIndex = -1;
                    for (int i = 0; i < static_cast<int>(component.m_PathPoints.Num()); ++i)
                    {
                        ImGui::PushID(i);
                        DrawVec3Control(("Point " + std::to_string(i) + "##PathJoint").c_str(), component.m_PathPoints[i]);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X"))
                            removeIndex = i;
                        ImGui::PopID();
                    }
                    if (removeIndex >= 0)
                        component.m_PathPoints.RemoveAt(removeIndex, 1, EAllowShrinking::No);
                    if (ImGui::Button("Add Point##PathJoint"))
                    {
                        const glm::vec3 next = component.m_PathPoints.IsEmpty()
                                                   ? glm::vec3(0.0f)
                                                   : component.m_PathPoints.Last() + glm::vec3(1.0f, 0.0f, 0.0f);
                        component.m_PathPoints.Add(next);
                    }
                    if (component.m_PathPoints.Num() < 2)
                        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Path needs at least 2 points.");

                    ImGui::Checkbox("Looping##PathJoint", &component.m_PathIsLooping);

                    // Rotation constraint mode (mirrors Jolt EPathRotationConstraintType).
                    const char* pathRotStrings[] = { "Free", "Constrain Tangent", "Constrain Normal", "Constrain Binormal", "Constrain To Path", "Fully Constrained" };
                    if (const char* current = pathRotStrings[static_cast<int>(component.m_PathRotationMode)]; ImGui::BeginCombo("Rotation Mode##PathJoint", current))
                    {
                        for (int i = 0; i < IM_ARRAYSIZE(pathRotStrings); ++i)
                        {
                            const bool isSelected = (current == pathRotStrings[i]);
                            if (ImGui::Selectable(pathRotStrings[i], isSelected))
                                component.m_PathRotationMode = static_cast<JointPathRotationMode>(i);
                            if (isSelected)
                                ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }

                    // Along-path motor + friction (mirrors the Hinge/Slider motors).
                    drawMotorModeCombo("Motor Mode##PathMotor", component.m_PathMotorMode);
                    if (component.m_PathMotorMode == JointMotorMode::Velocity)
                        ImGui::DragFloat("Target Velocity (m/s)##PathMotor", &component.m_PathMotorTargetVelocity, 0.01f, -1000.0f, 1000.0f);
                    else if (component.m_PathMotorMode == JointMotorMode::Position)
                        ImGui::DragFloat("Target Fraction##PathMotor", &component.m_PathMotorTargetFraction, 0.01f, 0.0f, 1.0e9f);
                    if (component.m_PathMotorMode != JointMotorMode::Off)
                        ImGui::DragFloat("Max Motor Force (N)##PathMotor", &component.m_PathMaxMotorForce, 1.0f, 0.0f, 1.0e9f);
                    ImGui::DragFloat("Max Friction Force (N)##PathMotor", &component.m_PathMaxFrictionForce, 1.0f, 0.0f, 1.0e9f);
                    break;
                }
                case JointType3D::Fixed:
                case JointType3D::Point:
                default:
                    break;
            }

            // Breakable thresholds (any joint type). 0 = unbreakable on that axis;
            // at runtime the joint snaps when its constraint force/torque exceeds
            // the threshold, firing a JointBrokeEvent.
            ImGui::Separator();
            ImGui::TextDisabled("Breakable (0 = unbreakable)");
            ImGui::DragFloat("Break Force (N)##PhysicsJoint3D", &component.m_BreakForce, 1.0f, 0.0f, 1.0e9f);
            ImGui::DragFloat("Break Torque (N\xC2\xB7m)##PhysicsJoint3D", &component.m_BreakTorque, 1.0f, 0.0f, 1.0e9f); });

        DrawComponent<RagdollComponent>("Ragdoll", entity, [](auto& component)
                                        {
            ImGui::Checkbox("Enabled##Ragdoll", &component.m_Enabled);
            ImGui::DragFloat("Bone Mass (kg)##Ragdoll", &component.m_BoneMass, 0.01f, 1.0e-3f, 1.0e6f);
            ImGui::DragFloat("Bone Radius (m)##Ragdoll", &component.m_BoneRadius, 0.005f, 1.0e-3f, 1.0e3f);
            ImGui::DragFloat("Swing Limit (deg)##Ragdoll", &component.m_SwingLimitDeg, 0.5f, 0.0f, 180.0f);
            ImGui::DragFloat("Twist Limit (deg)##Ragdoll", &component.m_TwistLimitDeg, 0.5f, 0.0f, 180.0f);
            ImGui::TextDisabled("Skeleton: from this entity's SkeletonComponent");
            ImGui::TextDisabled("Built at play; bones missing a body get a dynamic one."); });

        DrawComponent<ClothComponent>("Cloth", entity, [this, entity](auto& component)
                                      {
            ImGui::Checkbox("Enabled##Cloth", &component.m_Enabled);

            // Grid resolution (particles per axis). Clamped to [2, 128] to match
            // JoltShapes::CreateClothSharedSettings so a huge value can't explode the
            // particle count. Editing via a temp int since m_Columns/m_Rows are u32.
            int cols = static_cast<int>(component.m_Columns);
            if (ImGui::DragInt("Columns##Cloth", &cols, 0.25f, 2, 128))
                component.m_Columns = static_cast<u32>(std::clamp(cols, 2, 128));
            int rows = static_cast<int>(component.m_Rows);
            if (ImGui::DragInt("Rows##Cloth", &rows, 0.25f, 2, 128))
                component.m_Rows = static_cast<u32>(std::clamp(rows, 2, 128));

            ImGui::DragFloat("Width (m)##Cloth", &component.m_Width, 0.05f, 0.01f, 1000.0f);
            ImGui::DragFloat("Height (m)##Cloth", &component.m_Height, 0.05f, 0.01f, 1000.0f);
            ImGui::DragFloat("Mass (kg)##Cloth", &component.m_Mass, 0.05f, 1.0e-3f, 1.0e4f);

            ImGui::DragFloat("Compliance##Cloth", &component.m_Compliance, 0.0001f, 0.0f, 10.0f, "%.4f");
            ImGui::SetItemTooltip("Stretch/shear inverse stiffness (m/N). 0 = inextensible.");
            ImGui::DragFloat("Bend Compliance##Cloth", &component.m_BendCompliance, 0.0001f, 0.0f, 10.0f, "%.4f");
            ImGui::SetItemTooltip("How easily the sheet folds. 0 = stiff; larger = softer folds.");
            ImGui::DragFloat("Linear Damping##Cloth", &component.m_LinearDamping, 0.005f, 0.0f, 10.0f);
            ImGui::DragFloat("Pressure##Cloth", &component.m_Pressure, 0.05f, 0.0f, 1000.0f);
            ImGui::SetItemTooltip("0 = a flat sheet; > 0 inflates the closed surface like a balloon.");

            int iterations = static_cast<int>(component.m_Iterations);
            if (ImGui::DragInt("Iterations##Cloth", &iterations, 0.1f, 1, 32))
                component.m_Iterations = static_cast<u32>(std::clamp(iterations, 1, 32));

            // Which vertices are pinned (given zero inverse mass). When a skeleton
            // attachment is set below, these pinned vertices are what follows the bone.
            const char* attachmentStrings[] = { "None", "Top Edge", "Top Corners", "Left Edge" };
            if (const char* current = attachmentStrings[static_cast<int>(component.m_Attachment)]; ImGui::BeginCombo("Pinned Vertices##Cloth", current))
            {
                for (int i = 0; i < IM_ARRAYSIZE(attachmentStrings); ++i)
                {
                    const bool isSelected = (current == attachmentStrings[i]);
                    if (ImGui::Selectable(attachmentStrings[i], isSelected))
                        component.m_Attachment = static_cast<ClothAttachment>(i);
                    if (isSelected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::SliderFloat("Wind Influence##Cloth", &component.m_WindInfluence, 0.0f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("How strongly the scene WindSystem pushes this cloth (0 = ignore wind).");

            ImGui::SeparatorText("Skeleton Attachment (cape)");

            // Attachment-entity picker (drag an entity from the hierarchy here). Empty
            // (0) means "no skeleton attachment" — the pinned vertices stay welded to the
            // world. Mirrors the Physics Joint 3D connected-body picker.
            const u64 attach = static_cast<u64>(component.m_AttachmentEntity);
            std::string attachLabel;
            if (attach == 0)
                attachLabel = "(None — pinned to world)";
            else if (auto opt = m_Context ? m_Context->TryGetEntityWithUUID(component.m_AttachmentEntity) : std::nullopt; opt)
                attachLabel = opt->template GetComponent<TagComponent>().Tag;
            else
                attachLabel = std::to_string(attach) + " (missing)";

            ImGui::Text("Attachment Entity:");
            ImGui::SameLine();
            ImGui::Button((attachLabel + "##ClothAttachEntity").c_str());
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
                {
                    UUID dropped = *static_cast<const UUID*>(payload->Data);
                    if (dropped != entity.GetUUID())
                        component.m_AttachmentEntity = dropped;
                }
                ImGui::EndDragDropTarget();
            }
            if (attach != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##ClothAttachEntity"))
                    component.m_AttachmentEntity = 0;
            }

            // Bone name on the attachment entity's skeleton. Empty (or unresolved) falls
            // back to the attachment entity's own transform, so a plain socket works too.
            char boneBuffer[256];
            ::memset(boneBuffer, 0, sizeof(boneBuffer));
            std::strncpy(boneBuffer, component.m_AttachmentBone.c_str(), sizeof(boneBuffer) - 1);
            if (ImGui::InputText("Attachment Bone##Cloth", boneBuffer, sizeof(boneBuffer)))
                component.m_AttachmentBone = std::string(boneBuffer);
            ImGui::SetItemTooltip("Bone name on the attachment entity's skeleton; empty = follow its root transform.");

            ImGui::TextDisabled("Soft body is (re)built at play from these fields."); });

        // Audio Components

        // Resolves component's StartEvent against the registry and updates StartCommandID
        // accordingly (clears it if unresolved or no registry is available). Shared by every
        // start-event edit path below so they can't drift out of sync with each other.
        static auto ResolveStartCommandID = [](AudioSourceComponent& component, Audio::AudioCommandRegistry* registry)
        {
            if (registry)
            {
                if (auto resolved = Audio::CommandID::FromString(component.GetStartEvent()); registry->Contains(resolved))
                {
                    component.SetStartCommandID(resolved);
                    return;
                }
            }
            component.SetStartCommandID({});
        };

        DrawComponent<AudioSourceComponent>("Audio Source", entity, [this](auto& component)
                                            {
            ImGui::Text("Audio Source: %s", component.Source ? "Loaded" : "None");
            if (component.Source)
            {
                ImGui::Text("File: %s", component.Source->GetPath());
            }

            // SoundConfig (.olosoundc) preset. Assigning one stamps its values into the inline
            // Config below for instant editor feedback and is re-applied at play
            // (Scene::InitAudioRuntime). Drag a .olosoundc from the content browser onto the button.
            std::string presetLabel = component.GetSoundConfigHandle() != 0
                ? "Preset: " + std::to_string(static_cast<u64>(component.GetSoundConfigHandle()))
                : "Preset: <none — drag a .olosoundc here>";
            ImGui::Button(presetLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::SoundConfig)
                        {
                            component.SetSoundConfigHandle(handle);
                            // Stamp the preset into Config immediately so the fields below preview it.
                            if (auto preset = AssetManager::GetAsset<SoundConfigAsset>(handle))
                                component.GetConfig() = preset->m_Config;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a SoundConfig (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.GetSoundConfigHandle() != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##SoundConfig"))
                {
                    component.SetSoundConfigHandle(0);
                }
                ImGui::SetItemTooltip("Unlinks the preset; the values already stamped into the fields below stay.");
            }
            ImGui::Separator();

            auto& config = component.GetConfig();
            ImGui::DragFloat("Volume##AudioSource", &config.VolumeMultiplier, 0.01f, 0.0f, 2.0f);
            ImGui::DragFloat("Pitch##AudioSource", &config.PitchMultiplier, 0.01f, 0.1f, 3.0f);
            ImGui::DragFloat("Priority##AudioSource", &config.Priority, 0.01f, 0.0f, 1.0f);
            ImGui::SetItemTooltip("Voice-budget importance. When more sounds play than the concurrent-voice cap allows,\n"
                                  "the lowest-scoring voices are stolen and virtualized (silent, but still advancing, so a\n"
                                  "loop resumes in phase). Score = Priority x current gain x distance to the listener.\n"
                                  "0.5 is neutral; raise it for sounds that must survive, lower it for ones that should yield first.");
            ImGui::Checkbox("Play On Awake##AudioSource", &config.PlayOnAwake);
            ImGui::Checkbox("Looping##AudioSource", &config.Looping);

            ImGui::Separator();
            ImGui::Text("Spatialization");
            ImGui::Checkbox("Spatialization##AudioSource", &config.Spatialization);

            if (config.Spatialization)
            {
                const char* attenuationModels[] = { "None", "Inverse", "Linear", "Exponential" };
                if (int currentModel = static_cast<int>(config.AttenuationModel); ImGui::Combo("Attenuation Model##AudioSource", &currentModel, attenuationModels, IM_ARRAYSIZE(attenuationModels)))
                    config.AttenuationModel = static_cast<AttenuationModelType>(currentModel);

                ImGui::DragFloat("Roll Off##AudioSource", &config.RollOff, 0.1f, 0.0f, 10.0f);
                ImGui::DragFloat("Min Gain##AudioSource", &config.MinGain, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Max Gain##AudioSource", &config.MaxGain, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Min Distance##AudioSource", &config.MinDistance, 0.1f, 0.0f, 100.0f);
                ImGui::DragFloat("Max Distance##AudioSource", &config.MaxDistance, 1.0f, 0.0f, 1000.0f);

                ImGui::Separator();
                ImGui::Text("Cone Settings");
                // ConeInnerAngle/ConeOuterAngle are stored in radians (miniaudio units); edit in degrees to match the serializer's radian clamp.
                f32 coneInnerDegrees = glm::degrees(config.ConeInnerAngle);
                if (ImGui::DragFloat("Inner Angle##AudioSource", &coneInnerDegrees, 1.0f, 0.0f, 360.0f))
                    config.ConeInnerAngle = glm::radians(coneInnerDegrees);
                f32 coneOuterDegrees = glm::degrees(config.ConeOuterAngle);
                if (ImGui::DragFloat("Outer Angle##AudioSource", &coneOuterDegrees, 1.0f, 0.0f, 360.0f))
                    config.ConeOuterAngle = glm::radians(coneOuterDegrees);
                ImGui::DragFloat("Outer Gain##AudioSource", &config.ConeOuterGain, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Doppler Factor##AudioSource", &config.DopplerFactor, 0.1f, 0.0f, 10.0f);

                ImGui::Separator();
                ImGui::Text("VBAP Panning");
                ImGui::SliderFloat("Spread##AudioSource", &config.Spread, 0.0f, 1.0f, "%.3f");
                ImGui::SetItemTooltip("Virtual source spread [0..1]. 1.0 = full spread");
                ImGui::SliderFloat("Focus##AudioSource", &config.Focus, 0.0f, 1.0f, "%.3f");
                ImGui::SetItemTooltip("Channel focus [0..1]. 1.0 = fully focused");
            }

            ImGui::Separator();
            ImGui::Text("DSP Filters");
            ImGui::SliderFloat("Low-Pass Cutoff##AudioSource", &config.LowPassCutoff, 0.0f, 1.0f, "%.3f");
            ImGui::SetItemTooltip("Normalized cutoff [0..1]. 1.0 = 20 kHz (bypassed)");
            ImGui::SliderFloat("High-Pass Cutoff##AudioSource", &config.HighPassCutoff, 0.0f, 1.0f, "%.3f");
            ImGui::SetItemTooltip("Normalized cutoff [0..1]. 0.0 = 20 Hz (bypassed)");
            ImGui::SliderFloat("Reverb Send##AudioSource", &config.ReverbSend, 0.0f, 1.0f, "%.3f");
            ImGui::SetItemTooltip("Reverb send level [0..1]");

            ImGui::Separator();
            ImGui::Text("Event System");
            bool useEventSystem = component.GetUseEventSystem();
            if (bool prev = useEventSystem; ImGui::Checkbox("Use Event System##AudioSource", &useEventSystem))
            {
                component.SetUseEventSystem(useEventSystem);
                if (useEventSystem && !prev)
                {
                    ResolveStartCommandID(component, m_Context->GetAudioCommandRegistry());
                }
            }
            if (component.GetUseEventSystem())
            {
                char eventBuf[256] = {};
                std::strncpy(eventBuf, component.GetStartEvent().c_str(), sizeof(eventBuf) - 1);
                if (ImGui::InputText("Start Event##AudioSource", eventBuf, sizeof(eventBuf)))
                {
                    component.SetStartEvent(eventBuf);
                    ResolveStartCommandID(component, m_Context->GetAudioCommandRegistry());
                }

                // Validate against registry if available; re-resolve stale IDs
                bool validated = false;
                if (auto* reg = m_Context->GetAudioCommandRegistry())
                {
                    if (!component.GetStartEvent().empty() && !component.GetStartCommandID().IsValid())
                    {
                        if (auto resolved = Audio::CommandID::FromString(component.GetStartEvent()); reg->Contains(resolved))
                        {
                            component.SetStartCommandID(resolved);
                        }
                    }
                    if (component.GetStartCommandID().IsValid())
                    {
                        validated = reg->Contains(component.GetStartCommandID());
                    }
                }

                if (component.GetStartEvent().empty())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "No event name set");
                }
                else if (!component.GetStartCommandID().IsValid())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Unresolved start event");
                }
                else if (!validated && m_Context->IsRunning())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "CommandID: %u (not found in registry)", component.GetStartCommandID().ID);
                }
                else
                {
                    ImGui::Text("CommandID: %u", component.GetStartCommandID().ID);
                }
            } });

        DrawComponent<AudioListenerComponent>("Audio Listener", entity, [](auto& component)
                                              {
            ImGui::Checkbox("Active##AudioListener", &component.Active);

            ImGui::Separator();
            ImGui::Text("Cone Settings");
            // ConeInnerAngle/ConeOuterAngle are stored in radians (miniaudio units); edit in degrees to match the serializer's radian clamp.
            f32 coneInnerDegrees = glm::degrees(component.Config.ConeInnerAngle);
            if (ImGui::DragFloat("Inner Angle##AudioListener", &coneInnerDegrees, 1.0f, 0.0f, 360.0f))
                component.Config.ConeInnerAngle = glm::radians(coneInnerDegrees);
            f32 coneOuterDegrees = glm::degrees(component.Config.ConeOuterAngle);
            if (ImGui::DragFloat("Outer Angle##AudioListener", &coneOuterDegrees, 1.0f, 0.0f, 360.0f))
                component.Config.ConeOuterAngle = glm::radians(coneOuterDegrees);
            ImGui::DragFloat("Outer Gain##AudioListener", &component.Config.ConeOuterGain, 0.01f, 0.0f, 1.0f); });

        DrawComponent<AudioSoundGraphComponent>("Audio Sound Graph", entity, [](auto& component)
                                                {
            // Asset display + drag-drop target. Until a content browser SOUNDGRAPH payload
            // type lands, we accept the generic CONTENT_BROWSER_ITEM and filter on AssetType
            // after import so dropping the wrong file produces a warning instead of silent
            // misbinding.
            std::string handleLabel = component.SoundGraphHandle != 0
                ? "Asset: " + std::to_string(static_cast<u64>(component.SoundGraphHandle))
                : "Asset: <none — drag a .olosoundgraph here>";
            ImGui::Button(handleLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::SoundGraph)
                        {
                            component.SoundGraphHandle = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a SoundGraph (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (component.SoundGraphHandle != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##SoundGraph"))
                {
                    component.SoundGraphHandle = 0;
                }
            }

            ImGui::Separator();
            ImGui::DragFloat("Volume##SoundGraph", &component.VolumeMultiplier, 0.01f, 0.0f, 4.0f);
            ImGui::DragFloat("Pitch##SoundGraph", &component.PitchMultiplier, 0.01f, 0.1f, 4.0f);
            ImGui::Checkbox("Looping##SoundGraph", &component.Looping);
            ImGui::Checkbox("Play On Awake##SoundGraph", &component.PlayOnAwake);

            ImGui::Separator();
            ImGui::Text("Runtime Sound: %s", component.Sound ? "Active" : "Not playing"); });

        // Video Components — accept a dropped video file (.mpg) and store its asset-relative
        // path. The runtime VideoPlayer is created by VideoSystem in play mode.
        const auto drawVideoPathPicker = [](std::string& videoPath, const char* idSuffix)
        {
            std::string label = videoPath.empty()
                                    ? std::string("File: <none — drag a video here>")
                                    : ("File: " + videoPath);
            ImGui::Button((label + "##" + idSuffix).c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path dropped = PathFromUtf8Payload(*payload);
                    std::string ext = dropped.extension().string();
                    std::ranges::transform(ext, ext.begin(), [](unsigned char c)
                                           { return static_cast<char>(std::tolower(c)); });
                    const bool isMpeg1 = (ext == ".mpg" || ext == ".mpeg" || ext == ".m1v");
#if defined(OLO_VIDEO_FFMPEG)
                    // FFmpeg-backed containers only count as video when the build can decode them.
                    const bool isFFmpegContainer = (ext == ".mp4" || ext == ".mov" || ext == ".m4v" || ext == ".mkv" || ext == ".webm" || ext == ".avi");
#else
                    const bool isFFmpegContainer = false;
#endif
                    if (isMpeg1 || isFFmpegContainer)
                        videoPath = Project::GetAssetRelativeFileSystemPath(dropped).generic_string();
                    else
                        OLO_WARN("Dropped file is not a recognised/decodable video: {0}", dropped.filename().string());
                }
                ImGui::EndDragDropTarget();
            }
            if (!videoPath.empty())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton((std::string("Clear##") + idSuffix).c_str()))
                    videoPath.clear();
            }
        };

        DrawComponent<VideoOverlayComponent>("Video Overlay", entity, [&drawVideoPathPicker](auto& component)
                                             {
            drawVideoPathPicker(component.VideoPath, "VideoOverlay");
            ImGui::Separator();
            ImGui::Checkbox("Play On Start##VideoOverlay", &component.PlayOnStart);
            ImGui::Checkbox("Skip On Input##VideoOverlay", &component.SkipOnInput);
            ImGui::Checkbox("Looping##VideoOverlay", &component.Looping);
            ImGui::DragFloat("Volume##VideoOverlay", &component.Volume, 0.01f, 0.0f, 1.0f);

            ImGui::Separator();
            if (component.Player)
            {
                ImGui::Text("Runtime: %s  (%.1f / %.1fs)",
                    component.Player->IsPlaying() ? "Playing" : (component.Player->IsPaused() ? "Paused" : "Stopped"),
                    component.Player->GetCurrentTime(), component.Player->GetDuration());
                if (ImGui::SmallButton("Play##VideoOverlayRt")) component.Player->Play();
                ImGui::SameLine();
                if (ImGui::SmallButton("Pause##VideoOverlayRt")) component.Player->Pause();
                ImGui::SameLine();
                if (ImGui::SmallButton("Stop##VideoOverlayRt")) component.Player->Stop();
            }
            else
            {
                ImGui::TextDisabled("Runtime: not playing (enter play mode)");
            } });

        DrawComponent<VideoSurfaceComponent>("Video Surface", entity, [&drawVideoPathPicker](auto& component)
                                             {
            drawVideoPathPicker(component.VideoPath, "VideoSurface");
            ImGui::Separator();
            ImGui::Checkbox("Auto Play##VideoSurface", &component.AutoPlay);
            ImGui::Checkbox("Looping##VideoSurface", &component.Looping);
            ImGui::DragFloat("Volume##VideoSurface", &component.Volume, 0.01f, 0.0f, 1.0f);
            ImGui::TextWrapped("The decoded video is bound to this entity's material albedo. "
                               "Add a Material component and a mesh to display it.");

            ImGui::Separator();
            if (component.Player)
            {
                ImGui::Text("Runtime: %s  (%.1f / %.1fs)",
                    component.Player->IsPlaying() ? "Playing" : (component.Player->IsPaused() ? "Paused" : "Stopped"),
                    component.Player->GetCurrentTime(), component.Player->GetDuration());
                if (ImGui::SmallButton("Play##VideoSurfaceRt")) component.Player->Play();
                ImGui::SameLine();
                if (ImGui::SmallButton("Pause##VideoSurfaceRt")) component.Player->Pause();
                ImGui::SameLine();
                if (ImGui::SmallButton("Stop##VideoSurfaceRt")) component.Player->Stop();
            }
            else
            {
                ImGui::TextDisabled("Runtime: not playing (enter play mode)");
            } });

        // Animation Components
        DrawComponent<AnimationStateComponent>("Animation State", entity, [](auto& component)
                                               {
            const char* stateStrings[] = { "Idle", "Bounce", "Custom" };
            if (int currentState = static_cast<int>(component.m_State); ImGui::Combo("State##AnimationState", &currentState, stateStrings, IM_ARRAYSIZE(stateStrings)))
                component.m_State = static_cast<AnimationStateComponent::State>(currentState);

            ImGui::Text("Current Clip: %s", component.m_CurrentClip ? "Loaded" : "None");
            ImGui::Text("Next Clip: %s", component.m_NextClip ? "Loaded" : "None");

            ImGui::DragFloat("Current Time##AnimationState", &component.m_CurrentTime, 0.01f, 0.0f, 100.0f);
            ImGui::DragFloat("Blend Duration##AnimationState", &component.m_BlendDuration, 0.01f, 0.0f, 5.0f);
            ImGui::Checkbox("Root Motion##AnimationState", &component.m_RootMotion);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("In Play, a clip's root-bone travel moves the entity (a walk walks).\nThe editor preview stays in place.");

            if (component.m_Blending)
            {
                ImGui::Text("Blending: %.2f", component.m_BlendFactor);
                ImGui::ProgressBar(component.m_BlendFactor, ImVec2(-1, 0), "Blend Progress");
            }

            ImGui::Text("Bone Entities: %zu", component.m_BoneEntityIds.size()); });

        DrawComponent<AnimationGraphComponent>("Animation Graph", entity, [](auto& component)
                                               {
            ImGui::Text("Asset Handle: %llu", static_cast<unsigned long long>(component.AnimationGraphAssetHandle));
            ImGui::Text("Runtime Graph: %s", component.RuntimeGraph ? "Loaded" : "None");
            if (component.RuntimeGraph)
            {
                ImGui::Text("Layers: %zu", component.RuntimeGraph->Layers.size());
                ImGui::Text("Current State: %s", component.RuntimeGraph->GetCurrentStateName().c_str());
            }

            ImGui::Separator();
            ImGui::Text("Parameters: %zu", component.Parameters.GetAll().size());
            for (auto const& [name, param] : component.Parameters.GetAll())
            {
                ImGui::BulletText("%s", name.c_str());
            } });

        DrawComponent<CinematicComponent>("Cinematic Sequence", entity, [this](auto& component)
                                          {
            // Sequence asset slot — drag a .olocine from the Content Browser.
            const std::string handleLabel = component.Sequence != 0
                ? "Sequence: " + std::to_string(static_cast<u64>(component.Sequence))
                : "Sequence: <none — drag a .olocine here>";
            ImGui::Button(handleLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::CinematicSequence)
                        {
                            component.Sequence = handle;
                            component.RuntimeSequence = nullptr; // force re-resolve
                            component.Stop();                     // rewind playhead for the new asset
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a CinematicSequence (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.Sequence != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##CinematicSeq"))
                {
                    component.Sequence = 0;
                    component.RuntimeSequence = nullptr;
                    component.Stop(); // rewind playhead when the asset is removed
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Edit in Timeline##CinematicSeq") && m_OpenCinematicTimeline)
                {
                    m_OpenCinematicTimeline(component.Sequence);
                }
            }

            ImGui::Separator();
            ImGui::Checkbox("Play On Start##Cinematic", &component.PlayOnStart);
            ImGui::SameLine();
            ImGui::Checkbox("Loop##Cinematic", &component.Loop);
            ImGui::DragFloat("Speed##Cinematic", &component.PlaybackSpeed, 0.05f, -16.0f, 16.0f); // negative = reverse, 0 = hold

            // Resolve for preview without committing to RuntimeSequence.
            Ref<CinematicSequence> seq = component.RuntimeSequence;
            if (!seq && component.Sequence != 0)
                seq = AssetManager::GetAsset<CinematicSequence>(component.Sequence);

            if (!seq)
            {
                ImGui::TextDisabled("Assign a CinematicSequence asset to scrub / play.");
                return;
            }

            const f32 duration = seq->GetEffectiveDuration();
            ImGui::Text("Duration: %.2fs  |  Tracks  T:%zu C:%zu V:%zu E:%zu", duration,
                        seq->TransformTracks.size(), seq->CameraTracks.size(),
                        seq->VisibilityTracks.size(), seq->EventTracks.size());

            // Edit-mode scrubbing: pose the scene at the chosen time. Works in
            // the viewport without entering Play mode. Keep PreviousTime aligned
            // so a subsequent resume doesn't replay events from before the scrub.
            // Disabled while the scene is running: the runtime CinematicSystem
            // owns the playhead then, so scrubbing would fight its per-frame
            // advance (and double-write component.Time).
            const bool runtimeOwnsPlayhead = m_Context && m_Context->IsRunning();
            ImGui::BeginDisabled(runtimeOwnsPlayhead);
            f32 scrub = component.Time;
            if (ImGui::SliderFloat("Scrub##Cinematic", &scrub, 0.0f, duration > 0.0f ? duration : 1.0f) && !runtimeOwnsPlayhead)
            {
                component.Time = scrub;
                component.PreviousTime = scrub;
                if (m_Context)
                    CinematicSystem::ApplyAtTime(*m_Context, *seq, scrub);
            }
            ImGui::EndDisabled();

            const bool atEnd = component.Finished || component.Time >= duration;

            // Play/Pause toggle: Pause holds the playhead; Play resumes from it
            // (or restarts from 0 if it already ran to the end on a non-looping
            // sequence). Restart always rewinds to 0; Stop rewinds + repose.
            if (component.Playing)
            {
                if (ImGui::Button("Pause##Cinematic"))
                    component.Pause();
            }
            else if (ImGui::Button("Play##Cinematic"))
            {
                if (atEnd)
                    component.PlayFromStart();
                else
                    component.Play(); // resume from the current playhead
            }
            ImGui::SameLine();
            if (ImGui::Button("Restart##Cinematic"))
                component.PlayFromStart();
            ImGui::SameLine();
            if (ImGui::Button("Stop##Cinematic"))
            {
                component.Stop();
                if (m_Context)
                    CinematicSystem::ApplyAtTime(*m_Context, *seq, 0.0f);
            }

            // Edit-mode live preview. The runtime CinematicSystem already ticks
            // every CinematicComponent from Scene::OnUpdateRuntime in Play mode,
            // so only drive the playhead here when the scene is NOT running —
            // otherwise the selected component would advance twice per frame.
            // Shares Advance() with the runtime path so semantics match exactly.
            if (component.Playing && m_Context && !m_Context->IsRunning())
                CinematicSystem::Advance(*m_Context, component, *seq, ImGui::GetIO().DeltaTime);

            const char* stateLabel = component.Playing ? "Playing" : (atEnd ? "Finished" : "Paused");
            ImGui::Text("State: %s  t=%.2fs / %.2fs", stateLabel,
                        static_cast<double>(component.Time), static_cast<double>(duration));
            ImGui::TextDisabled("Pause/Play resumes where you left off; preview runs while this entity is selected."); });

        DrawComponent<SkeletonComponent>("Skeleton", entity, [](auto& component)
                                         {
            ImGui::Text("Skeleton: %s", component.m_Skeleton ? "Loaded" : "None");
            if (component.m_Skeleton)
            {
                ImGui::Text("Bones: %zu", component.m_Skeleton->m_BoneNames.size());
            }

            if (ImGui::Button("Invalidate Cache##Skeleton"))
            {
                component.InvalidateCache();
            } });

        DrawComponent<MorphTargetComponent>("Morph Targets", entity, [](auto& component)
                                            {
            if (!component.MorphTargets || component.MorphTargets->GetTargetCount() == 0)
            {
                ImGui::TextDisabled("No morph targets loaded");
                return;
            }

            ImGui::Text("Targets: %u", component.MorphTargets->GetTargetCount());
            ImGui::Separator();

            for (const auto& target : component.MorphTargets->Targets)
            {
                f32 weight = component.GetWeight(target.Name);
                if (ImGui::SliderFloat(target.Name.c_str(), &weight, 0.0f, 1.0f))
                {
                    component.SetWeight(target.Name, weight);
                }
            }

            ImGui::Separator();
            if (ImGui::Button("Reset All##MorphTargets"))
            {
                component.ResetAllWeights();
            }

            // Expression preset dropdown
            auto exprNames = FacialExpressionLibrary::GetExpressionNames();
            if (!exprNames.empty())
            {
                ImGui::Separator();
                ImGui::Text("Expression Presets");

                static int selectedExpr = -1;
                static f32 blendFactor = 1.0f;

                const char* preview = (selectedExpr >= 0 && selectedExpr < static_cast<int>(exprNames.size()))
                    ? exprNames[selectedExpr].c_str() : "Select...";

                if (ImGui::BeginCombo("Preset##ExprPreset", preview))
                {
                    for (int i = 0; i < static_cast<int>(exprNames.size()); ++i)
                    {
                        bool isSelected = (selectedExpr == i);
                        if (ImGui::Selectable(exprNames[i].c_str(), isSelected))
                            selectedExpr = i;
                        if (isSelected) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                ImGui::SliderFloat("Blend##ExprBlend", &blendFactor, 0.0f, 1.0f);

                if (selectedExpr >= 0 && selectedExpr < static_cast<int>(exprNames.size()))
                {
                    if (ImGui::Button("Apply Preset##ExprApply"))
                    {
                        FacialExpressionLibrary::ApplyExpression(component, exprNames[selectedExpr], blendFactor);
                    }
                }
            } });

        // --- UI Components ---

        DrawComponent<UICanvasComponent>("UI Canvas", entity, [](auto& component)
                                         {
            const char* renderModeStrings[] = { "Screen Space Overlay", "World Space" };
            if (const char* current = renderModeStrings[static_cast<int>(component.m_RenderMode)]; ImGui::BeginCombo("Render Mode", current))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const bool isSelected = (current == renderModeStrings[i]);
                    if (ImGui::Selectable(renderModeStrings[i], isSelected))
                        component.m_RenderMode = static_cast<UICanvasRenderMode>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::DragInt("Sort Order", &component.m_SortOrder);

            const char* scaleModeStrings[] = { "Constant Pixel Size", "Scale With Screen Size" };
            if (const char* current = scaleModeStrings[static_cast<int>(component.m_ScaleMode)]; ImGui::BeginCombo("Scale Mode", current))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const bool isSelected = (current == scaleModeStrings[i]);
                    if (ImGui::Selectable(scaleModeStrings[i], isSelected))
                        component.m_ScaleMode = static_cast<UICanvasScaleMode>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::DragFloat2("Reference Resolution", glm::value_ptr(component.m_ReferenceResolution), 1.0f, 1.0f, 7680.0f); });

        DrawComponent<UIRectTransformComponent>("UI Rect Transform", entity, [](auto& component)
                                                {
            ImGui::DragFloat2("Anchor Min", glm::value_ptr(component.m_AnchorMin), 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat2("Anchor Max", glm::value_ptr(component.m_AnchorMax), 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat2("Anchored Position", glm::value_ptr(component.m_AnchoredPosition));
            ImGui::DragFloat2("Size Delta", glm::value_ptr(component.m_SizeDelta));
            ImGui::DragFloat2("Pivot", glm::value_ptr(component.m_Pivot), 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("Rotation", &component.m_Rotation, 0.1f);
            ImGui::DragFloat2("Scale", glm::value_ptr(component.m_Scale), 0.01f, 0.01f, 10.0f); });

        const auto drawShape = [](auto& component)
        {
            ImGui::Checkbox("Pill / Badge", &component.m_Pill);
            ImGui::DragFloat4("Radii (TL TR BR BL)", glm::value_ptr(component.m_CornerRadii), 0.25f, 0.0f, 4096.0f);
            ImGui::DragFloat("Border Width", &component.m_BorderWidth, 0.1f, 0.0f, 4096.0f);
            ImGui::ColorEdit4("Border", glm::value_ptr(component.m_BorderColor));
            ImGui::Checkbox("Dashed Border", &component.m_DashedBorder);
            ImGui::Checkbox("Gradient", &component.m_Gradient);
            ImGui::ColorEdit4("Bottom Color", glm::value_ptr(component.m_GradientEnd));
            ImGui::DragFloat2("Shadow Offset", glm::value_ptr(component.m_ShadowOffset), 0.25f);
            ImGui::DragFloat("Shadow Blur", &component.m_ShadowBlur, 0.25f, 0.0f, 4096.0f);
            ImGui::ColorEdit4("Shadow", glm::value_ptr(component.m_ShadowColor));

            constexpr const char* outlineStrings[] = { "Rounded", "Notched", "Cut", "Arrow Right", "Arrow Left", "Pennant", "Triangle", "Diamond", "Ellipse",
                                                       "Arc", "Needle", "Line", "Arched", "Gabled", "Scalloped", "Perforated", "Torn", "Tag" };
            static_assert(std::size(outlineStrings) == static_cast<sizet>(UIOutline::Tag) + 1);
            if (int outline = static_cast<int>(component.m_Outline); ImGui::Combo("Outline", &outline, outlineStrings, static_cast<int>(std::size(outlineStrings))))
                component.m_Outline = static_cast<UIOutline>(outline);
            ImGui::DragFloat("Outline Size", &component.m_OutlineSize, 0.25f, 0.0f, 4096.0f);
            ImGui::DragFloat2("Outline Angles", glm::value_ptr(component.m_OutlineAngles), 1.0f, -360.0f, 360.0f);
            ImGui::ColorEdit4("Painted Line", glm::value_ptr(component.m_LineColor));
            ImGui::DragFloat("Line Width", &component.m_LineWidth, 0.1f, 0.0f, 4096.0f);
            ImGui::DragFloat("Line Inset", &component.m_LineInset, 0.1f, 0.0f, 4096.0f);
            ImGui::SliderFloat("Sheen", &component.m_Sheen, 0.0f, 1.0f);
            ImGui::DragFloat("Depth", &component.m_Depth, 0.1f, 0.0f, 4096.0f);
            ImGui::DragFloat("Hatch", &component.m_Hatch, 0.25f, -4096.0f, 4096.0f);
            ImGui::Checkbox("Radial Gradient", &component.m_Radial);
        };

        DrawComponent<UIPanelComponent>("UI Panel", entity, [drawShape](auto& component)
                                        {
            drawShape(component);
            ImGui::DragFloat("Texture Tile", &component.m_TextureTile, 1.0f, 0.0f, 4096.0f);
            ImGui::ColorEdit4("Background Color", glm::value_ptr(component.m_BackgroundColor)); });

        DrawComponent<UIImageComponent>("UI Image", entity, [](auto& component)
                                        {
            ImGui::ColorEdit4("Color", glm::value_ptr(component.m_Color));
            ImGui::InputText("Icon Name", &component.m_IconName);
            ImGui::DragFloat4("Border Insets (L,R,T,B)", glm::value_ptr(component.m_BorderInsets), 1.0f, 0.0f, 512.0f);

            ImGui::Button("Texture", ImVec2(100.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (auto const* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path texturePath = PathFromUtf8Payload(*payload);
                    auto manager = Project::GetAssetManager().As<EditorAssetManager>();
                    const auto texture = manager ? manager->ImportTexture(texturePath, /*srgb=*/true) : nullptr;
                    if (texture && texture->IsLoaded())
                        component.m_Texture = texture;
                }
                ImGui::EndDragDropTarget();
            } });

        DrawComponent<UITextComponent>("UI Text", entity, [](auto& component)
                                       {
            ImGui::InputTextMultiline("Text", &component.m_Text);
            ImGui::DragFloat("Font Size", &component.m_FontSize, 0.5f, 1.0f, 200.0f);
            ImGui::ColorEdit4("Color", glm::value_ptr(component.m_Color));

            const char* alignmentStrings[] = { "Top Left", "Top Center", "Top Right", "Middle Left", "Middle Center", "Middle Right", "Bottom Left", "Bottom Center", "Bottom Right" };
            if (const char* current = alignmentStrings[static_cast<int>(component.m_Alignment)]; ImGui::BeginCombo("Alignment", current))
            {
                for (int i = 0; i < 9; ++i)
                {
                    const bool isSelected = (current == alignmentStrings[i]);
                    if (ImGui::Selectable(alignmentStrings[i], isSelected))
                        component.m_Alignment = static_cast<UITextAlignment>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::DragFloat("Kerning", &component.m_Kerning, 0.025f);
            ImGui::DragFloat("Line Spacing", &component.m_LineSpacing, 0.025f);
            ImGui::Checkbox("Word Wrap", &component.m_WordWrap); });

        DrawComponent<DiscoveryObjectiveMarkerComponent>("Discovery Objective Marker", entity, [](auto& component)
                                                         { ImGui::Checkbox("Enabled", &component.m_Enabled); });

        DrawComponent<DiscoveryReadoutComponent>("Discovery Readout", entity, [](auto& component)
                                                 { ImGui::Checkbox("Enabled", &component.m_Enabled); });

        DrawComponent<UIButtonComponent>("UI Button", entity, [drawShape](auto& component)
                                         {
            drawShape(component);
            ImGui::Checkbox("Selected", &component.m_Selected);
            ImGui::ColorEdit4("Selected Color", glm::value_ptr(component.m_SelectedColor));
            ImGui::Checkbox("Dashed When Disabled", &component.m_DisabledDashed);
            ImGui::ColorEdit4("Normal Color", glm::value_ptr(component.m_NormalColor));
            ImGui::ColorEdit4("Hovered Color", glm::value_ptr(component.m_HoveredColor));
            ImGui::ColorEdit4("Pressed Color", glm::value_ptr(component.m_PressedColor));
            ImGui::ColorEdit4("Disabled Color", glm::value_ptr(component.m_DisabledColor));
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<UISliderComponent>("UI Slider", entity, [](auto& component)
                                         {
            ImGui::DragFloat("Value", &component.m_Value, 0.01f, component.m_MinValue, component.m_MaxValue);
            ImGui::DragFloat("Min Value", &component.m_MinValue, 0.1f);
            ImGui::DragFloat("Max Value", &component.m_MaxValue, 0.1f);

            const char* directionStrings[] = { "Left To Right", "Right To Left", "Top To Bottom", "Bottom To Top" };
            if (const char* current = directionStrings[static_cast<int>(component.m_Direction)]; ImGui::BeginCombo("Direction", current))
            {
                for (int i = 0; i < 4; ++i)
                {
                    const bool isSelected = (current == directionStrings[i]);
                    if (ImGui::Selectable(directionStrings[i], isSelected))
                        component.m_Direction = static_cast<UISliderDirection>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::ColorEdit4("Background Color", glm::value_ptr(component.m_BackgroundColor));
            ImGui::ColorEdit4("Fill Color", glm::value_ptr(component.m_FillColor));
            ImGui::ColorEdit4("Handle Color", glm::value_ptr(component.m_HandleColor));
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<UICheckboxComponent>("UI Checkbox", entity, [](auto& component)
                                           {
            ImGui::Checkbox("Is Checked", &component.m_IsChecked);
            ImGui::ColorEdit4("Unchecked Color", glm::value_ptr(component.m_UncheckedColor));
            ImGui::ColorEdit4("Checked Color", glm::value_ptr(component.m_CheckedColor));
            ImGui::ColorEdit4("Checkmark Color", glm::value_ptr(component.m_CheckmarkColor));
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<UIProgressBarComponent>("UI Progress Bar", entity, [](auto& component)
                                              {
            ImGui::DragFloat("Value", &component.m_Value, 0.01f, component.m_MinValue, component.m_MaxValue);
            ImGui::DragFloat("Min Value", &component.m_MinValue, 0.1f);
            ImGui::DragFloat("Max Value", &component.m_MaxValue, 0.1f);

            ImGui::DragInt("Segments", &component.m_Segments, 1, 1, 256);
            ImGui::DragFloat("Segment Gap", &component.m_SegmentGap, 0.25f, 0.0f, 4096.0f);
            ImGui::DragFloat("Corner Radius", &component.m_CornerRadius, 0.25f, 0.0f, 4096.0f);
            ImGui::InputText("Segment Icon", &component.m_SegmentIcon);
            const char* fillMethodStrings[] = { "Horizontal", "Vertical" };
            if (const char* current = fillMethodStrings[static_cast<int>(component.m_FillMethod)]; ImGui::BeginCombo("Fill Method", current))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const bool isSelected = (current == fillMethodStrings[i]);
                    if (ImGui::Selectable(fillMethodStrings[i], isSelected))
                        component.m_FillMethod = static_cast<UIFillMethod>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::ColorEdit4("Background Color", glm::value_ptr(component.m_BackgroundColor));
            ImGui::ColorEdit4("Fill Color", glm::value_ptr(component.m_FillColor)); });

        DrawComponent<UIInputFieldComponent>("UI Input Field", entity, [](auto& component)
                                             {
            ImGui::InputText("Text", &component.m_Text);
            ImGui::InputText("Placeholder", &component.m_Placeholder);
            ImGui::DragFloat("Font Size", &component.m_FontSize, 0.5f, 1.0f, 200.0f);
            ImGui::ColorEdit4("Text Color", glm::value_ptr(component.m_TextColor));
            ImGui::ColorEdit4("Placeholder Color", glm::value_ptr(component.m_PlaceholderColor));
            ImGui::ColorEdit4("Background Color", glm::value_ptr(component.m_BackgroundColor));
            if (int charLimit = component.m_CharacterLimit; ImGui::DragInt("Character Limit", &charLimit, 1, 0, 10000))
                component.m_CharacterLimit = charLimit;
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<UIDataComponent>("UI Data", entity, [](auto& component)
                                       {
            ImGui::InputText("View", &component.m_Source);
            ImGui::InputText("Columns (comma separated)", &component.m_Columns);
            ImGui::InputText("Key column", &component.m_KeyColumn);
            ImGui::InputText("C# auto-property", &component.m_Property);
            ImGui::InputText("Format key", &component.m_FormatKey);
            ImGui::InputText("Tooltip", &component.m_Tooltip);
            ImGui::InputText("Style", &component.m_Style);
            auto theme = static_cast<u64>(component.m_Theme);
            if (ImGui::InputScalar("Theme handle", ImGuiDataType_U64, &theme))
                component.m_Theme = AssetHandle(theme);
            ImGui::SliderInt("Row height", &component.m_RowHeight, 8, 512);
            ImGui::InputInt("Sort column (-1 for source order)", &component.m_SortColumn);
            ImGui::Checkbox("Descending", &component.m_Descending);
            ImGui::Combo("Chart", &component.m_ChartType, "None\0Line\0Bar\0"); });

        DrawComponent<UIScrollViewComponent>("UI Scroll View", entity, [](auto& component)
                                             {
            ImGui::DragFloat2("Scroll Position", glm::value_ptr(component.m_ScrollPosition));
            ImGui::DragFloat2("Content Size", glm::value_ptr(component.m_ContentSize), 1.0f, 0.0f, 10000.0f);

            const char* scrollDirStrings[] = { "Vertical", "Horizontal", "Both" };
            if (const char* current = scrollDirStrings[static_cast<int>(component.m_ScrollDirection)]; ImGui::BeginCombo("Scroll Direction", current))
            {
                for (int i = 0; i < 3; ++i)
                {
                    const bool isSelected = (current == scrollDirStrings[i]);
                    if (ImGui::Selectable(scrollDirStrings[i], isSelected))
                        component.m_ScrollDirection = static_cast<UIScrollDirection>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::DragFloat("Scroll Speed", &component.m_ScrollSpeed, 0.5f, 0.0f, 200.0f);
            ImGui::Checkbox("Show Horizontal Scrollbar", &component.m_ShowHorizontalScrollbar);
            ImGui::Checkbox("Show Vertical Scrollbar", &component.m_ShowVerticalScrollbar);
            ImGui::ColorEdit4("Scrollbar Color", glm::value_ptr(component.m_ScrollbarColor));
            ImGui::ColorEdit4("Scrollbar Track Color", glm::value_ptr(component.m_ScrollbarTrackColor)); });

        DrawComponent<UIDropdownComponent>("UI Dropdown", entity, [](auto& component)
                                           {
            if (int selectedIndex = component.m_SelectedIndex; ImGui::DragInt("Selected Index", &selectedIndex, 1, -1, static_cast<int>(component.m_Options.Num()) - 1))
                component.m_SelectedIndex = selectedIndex;

            ImGui::Text("Options (%d):", component.m_Options.Num());
            for (sizet i = 0; i < component.m_Options.Num(); ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                auto label = component.m_Options[i].m_Label.ToStdString();
                if (ImGui::InputText("##option", &label))
                    component.m_Options[i].m_Label = label;
                ImGui::SameLine();
                if (ImGui::SmallButton("X"))
                {
                    const int removedIndex = static_cast<int>(i);
                    component.m_Options.RemoveAt(i, 1, EAllowShrinking::No);
                    if (component.m_SelectedIndex == removedIndex)
                        component.m_SelectedIndex = -1;
                    else if (component.m_SelectedIndex > removedIndex)
                        --component.m_SelectedIndex;
                    else { /* No additional handling required. */ }
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Add Option"))
            {
                component.m_Options.Add({ "New Option" });
            }

            ImGui::ColorEdit4("Background Color", glm::value_ptr(component.m_BackgroundColor));
            ImGui::ColorEdit4("Highlight Color", glm::value_ptr(component.m_HighlightColor));
            ImGui::ColorEdit4("Text Color", glm::value_ptr(component.m_TextColor));
            ImGui::DragFloat("Font Size", &component.m_FontSize, 0.5f, 1.0f, 200.0f);
            ImGui::DragFloat("Item Height", &component.m_ItemHeight, 0.5f, 10.0f, 200.0f);
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<UIGridLayoutComponent>("UI Grid Layout", entity, [](auto& component)
                                             {
            ImGui::DragFloat2("Cell Size", glm::value_ptr(component.m_CellSize), 1.0f, 1.0f, 1000.0f);
            ImGui::DragFloat2("Spacing", glm::value_ptr(component.m_Spacing), 0.5f, 0.0f, 100.0f);
            ImGui::DragFloat4("Padding (L,R,T,B)", glm::value_ptr(component.m_Padding), 0.5f, 0.0f, 200.0f);

            const char* startCornerStrings[] = { "Upper Left", "Upper Right", "Lower Left", "Lower Right" };
            if (const char* current = startCornerStrings[static_cast<int>(component.m_StartCorner)]; ImGui::BeginCombo("Start Corner", current))
            {
                for (int i = 0; i < 4; ++i)
                {
                    const bool isSelected = (current == startCornerStrings[i]);
                    if (ImGui::Selectable(startCornerStrings[i], isSelected))
                        component.m_StartCorner = static_cast<UIGridLayoutStartCorner>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            const char* startAxisStrings[] = { "Horizontal", "Vertical" };
            if (const char* current = startAxisStrings[static_cast<int>(component.m_StartAxis)]; ImGui::BeginCombo("Start Axis", current))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const bool isSelected = (current == startAxisStrings[i]);
                    if (ImGui::Selectable(startAxisStrings[i], isSelected))
                        component.m_StartAxis = static_cast<UIGridLayoutAxis>(i);
                    if (isSelected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            int constraintCount = component.m_ConstraintCount;
            if (ImGui::DragInt("Constraint Count", &constraintCount, 1, 0, 100))
                component.m_ConstraintCount = constraintCount; });

        DrawComponent<UIToggleComponent>("UI Toggle", entity, [](auto& component)
                                         {
            ImGui::Checkbox("Is On", &component.m_IsOn);
            ImGui::ColorEdit4("Off Color", glm::value_ptr(component.m_OffColor));
            ImGui::ColorEdit4("On Color", glm::value_ptr(component.m_OnColor));
            ImGui::ColorEdit4("Knob Color", glm::value_ptr(component.m_KnobColor));
            ImGui::Checkbox("Interactable", &component.m_Interactable); });

        DrawComponent<ParticleSystemComponent>("Particle System", entity, [entity](auto& component)
                                               {
            auto& sys = component.System;
            auto& emitter = sys.Emitter;

            // Playback. Playing is not part of the component's undo equality (the
            // preview clears it by itself), so a click records its own entry.
            if (const bool wasPlaying = sys.Playing; ImGui::Checkbox("Playing", &sys.Playing) && s_DrawComponentCmdHistory && s_DrawComponentScene)
                s_DrawComponentCmdHistory->PushAlreadyExecuted(MakeParticlePlayingToggleCommand(s_DrawComponentScene, entity.GetUUID(), wasPlaying));
            ImGui::SameLine();
            if (ImGui::Button("Reset"))
                sys.Reset();
            ImGui::Checkbox("Looping", &sys.Looping);
            ImGui::DragFloat("Duration", &sys.Duration, 0.1f, 0.1f, 100.0f);
            ImGui::DragFloat("Playback Speed", &sys.PlaybackSpeed, 0.01f, 0.0f, 10.0f);
            ImGui::DragFloat("Warm Up Time", &sys.WarmUpTime, 0.1f, 0.0f, 10.0f);

            if (int maxP = static_cast<int>(sys.GetMaxParticles()); ImGui::DragInt("Max Particles", &maxP, 10, 1, 100000))
                sys.SetMaxParticles(static_cast<u32>(maxP));
            ImGui::Text("Alive: %u", sys.GetAliveCount());

            const char* spaceItems[] = { "Local", "World" };
            if (int spaceIdx = static_cast<int>(sys.SimulationSpace); ImGui::Combo("Simulation Space", &spaceIdx, spaceItems, 2))
                sys.SimulationSpace = static_cast<ParticleSpace>(spaceIdx);

            // Emission
            DrawParticleEmissionSection(emitter);

            // Texture
            DrawParticleRenderingSection(component, sys);

            // Texture Sheet Animation
            if (ImGui::CollapsingHeader("Texture Sheet Animation"))
            {
                ImGui::Checkbox("Sheet Enabled", &sys.TextureSheetModule.Enabled);
                if (sys.TextureSheetModule.Enabled)
                {
                    int gridX = static_cast<int>(sys.TextureSheetModule.GridX);
                    int gridY = static_cast<int>(sys.TextureSheetModule.GridY);
                    int totalFrames = static_cast<int>(sys.TextureSheetModule.TotalFrames);
                    if (ImGui::DragInt("Grid X", &gridX, 1, 1, 64))
                        sys.TextureSheetModule.GridX = static_cast<u32>(gridX);
                    if (ImGui::DragInt("Grid Y", &gridY, 1, 1, 64))
                        sys.TextureSheetModule.GridY = static_cast<u32>(gridY);
                    if (ImGui::DragInt("Total Frames", &totalFrames, 1, 1, 4096))
                        sys.TextureSheetModule.TotalFrames = static_cast<u32>(totalFrames);
                    const char* sheetModes[] = { "Over Lifetime", "By Speed" };
                    if (int sheetIdx = static_cast<int>(sys.TextureSheetModule.Mode); ImGui::Combo("Animation Mode", &sheetIdx, sheetModes, 2))
                        sys.TextureSheetModule.Mode = static_cast<TextureSheetAnimMode>(sheetIdx);
                    if (sys.TextureSheetModule.Mode == TextureSheetAnimMode::BySpeed)
                        ImGui::DragFloat("Speed Range", &sys.TextureSheetModule.SpeedRange, 0.1f, 0.1f, 100.0f);
                }
            }

            // Modules
            if (ImGui::CollapsingHeader("Gravity"))
            {
                ImGui::Checkbox("Gravity Enabled", &sys.GravityModule.Enabled);
                ImGui::DragFloat3("Gravity", glm::value_ptr(sys.GravityModule.Gravity), 0.1f);
            }
            if (ImGui::CollapsingHeader("Drag"))
            {
                ImGui::Checkbox("Drag Enabled", &sys.DragModule.Enabled);
                ImGui::DragFloat("Drag Coefficient", &sys.DragModule.DragCoefficient, 0.01f, 0.0f, 10.0f);
            }
            if (ImGui::CollapsingHeader("Color Over Lifetime"))
            {
                ImGui::Checkbox("Color OL Enabled", &sys.ColorModule.Enabled);
                if (sys.ColorModule.Enabled)
                {
                    DrawParticleCurve4Editor("Color Curve", sys.ColorModule.ColorCurve);
                }
            }
            if (ImGui::CollapsingHeader("Size Over Lifetime"))
            {
                ImGui::Checkbox("Size OL Enabled", &sys.SizeModule.Enabled);
                if (sys.SizeModule.Enabled)
                {
                    DrawParticleCurveEditor("Size Curve", sys.SizeModule.SizeCurve, 0.0f, 2.0f);
                }
            }
            if (ImGui::CollapsingHeader("Velocity Over Lifetime"))
            {
                ImGui::Checkbox("Velocity OL Enabled", &sys.VelocityModule.Enabled);
                if (sys.VelocityModule.Enabled)
                {
                    ImGui::DragFloat3("Linear Acceleration", glm::value_ptr(sys.VelocityModule.LinearAcceleration), 0.1f);
                    ImGui::DragFloat("Speed Multiplier", &sys.VelocityModule.SpeedMultiplier, 0.01f, 0.0f, 10.0f);
                    DrawParticleCurveEditor("Speed Curve", sys.VelocityModule.SpeedCurve, 0.0f, 2.0f);
                }
            }
            if (ImGui::CollapsingHeader("Rotation Over Lifetime"))
            {
                ImGui::Checkbox("Rotation OL Enabled", &sys.RotationModule.Enabled);
                ImGui::DragFloat("Angular Velocity", &sys.RotationModule.AngularVelocity, 1.0f, -1000.0f, 1000.0f);
            }
            if (ImGui::CollapsingHeader("Noise"))
            {
                ImGui::Checkbox("Noise Enabled", &sys.NoiseModule.Enabled);
                ImGui::DragFloat("Noise Strength", &sys.NoiseModule.Strength, 0.1f, 0.0f, 100.0f);
                ImGui::DragFloat("Noise Frequency", &sys.NoiseModule.Frequency, 0.1f, 0.0f, 100.0f);
            }

            // Collision, force fields, trails and sub-emitters
            if (ImGui::CollapsingHeader("Collision"))
            {
                ImGui::Checkbox("Collision Enabled", &sys.CollisionModule.Enabled);
                const char* collisionModes[] = { "World Plane", "Scene Raycast" };
                if (int modeIdx = static_cast<int>(sys.CollisionModule.Mode); ImGui::Combo("Collision Mode", &modeIdx, collisionModes, 2))
                    sys.CollisionModule.Mode = static_cast<CollisionMode>(modeIdx);
                if (sys.CollisionModule.Mode == CollisionMode::WorldPlane)
                {
                    if (ImGui::DragFloat3("Plane Normal", glm::value_ptr(sys.CollisionModule.PlaneNormal), 0.01f, -1.0f, 1.0f))
                    {
                        f32 len = glm::length(sys.CollisionModule.PlaneNormal);
                        sys.CollisionModule.PlaneNormal = (len > 0.0001f) ? sys.CollisionModule.PlaneNormal / len : glm::vec3(0.0f, 1.0f, 0.0f);
                    }
                    ImGui::DragFloat("Plane Offset", &sys.CollisionModule.PlaneOffset, 0.1f);
                }
                ImGui::DragFloat("Bounce", &sys.CollisionModule.Bounce, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Lifetime Loss", &sys.CollisionModule.LifetimeLoss, 0.01f, 0.0f, 1.0f);
                ImGui::Checkbox("Kill On Collide", &sys.CollisionModule.KillOnCollide);
            }
            if (ImGui::CollapsingHeader("Force Fields"))
            {
                const char* ffTypes[] = { "Attraction", "Repulsion", "Vortex" };
                for (sizet fi = 0; fi < sys.ForceFields.Num(); ++fi)
                {
                    auto& ff = sys.ForceFields[fi];
                    ImGui::PushID(static_cast<int>(fi));
                    if (std::string label = "Force Field " + std::to_string(fi); ImGui::TreeNode(label.c_str()))
                    {
                        ImGui::Checkbox("Enabled", &ff.Enabled);
                        if (int ffIdx = static_cast<int>(ff.Type); ImGui::Combo("Force Type", &ffIdx, ffTypes, 3))
                            ff.Type = static_cast<ForceFieldType>(ffIdx);
                        ImGui::DragFloat3("Position", glm::value_ptr(ff.Position), 0.1f);
                        ImGui::DragFloat("Strength", &ff.Strength, 0.1f, 0.0f, 1000.0f);
                        ImGui::DragFloat("Radius", &ff.Radius, 0.1f, 0.01f, 1000.0f);
                        if (ff.Type == ForceFieldType::Vortex)
                        {
                            if (ImGui::DragFloat3("Vortex Axis", glm::value_ptr(ff.Axis), 0.01f, -1.0f, 1.0f))
                            {
                                f32 len = glm::length(ff.Axis);
                                ff.Axis = (len > 0.0001f) ? ff.Axis / len : glm::vec3(0.0f, 1.0f, 0.0f);
                            }
                        }
                        if (ImGui::Button("Remove"))
                        {
                            sys.ForceFields.RemoveAt(fi, 1, EAllowShrinking::No);
                            ImGui::TreePop();
                            ImGui::PopID();
                            break;
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (ImGui::Button("Add Force Field"))
                {
                    sys.ForceFields.Emplace_GetRef();
                }
            }
            if (ImGui::CollapsingHeader("Trail"))
            {
                ImGui::Checkbox("Trail Enabled", &sys.TrailModule.Enabled);
                if (int maxPts = static_cast<int>(sys.TrailModule.MaxTrailPoints); ImGui::DragInt("Max Trail Points", &maxPts, 1, 2, 128))
                    sys.TrailModule.MaxTrailPoints = static_cast<u32>(maxPts);
                ImGui::DragFloat("Trail Lifetime", &sys.TrailModule.TrailLifetime, 0.01f, 0.01f, 10.0f);
                ImGui::DragFloat("Min Vertex Distance", &sys.TrailModule.MinVertexDistance, 0.01f, 0.001f, 10.0f);
                ImGui::DragFloat("Width Start", &sys.TrailModule.WidthStart, 0.01f, 0.001f, 10.0f);
                ImGui::DragFloat("Width End", &sys.TrailModule.WidthEnd, 0.01f, 0.0f, 10.0f);
                ImGui::ColorEdit4("Trail Color Start", glm::value_ptr(sys.TrailModule.ColorStart));
                ImGui::ColorEdit4("Trail Color End", glm::value_ptr(sys.TrailModule.ColorEnd));
            }
            if (ImGui::CollapsingHeader("Sub-Emitter"))
            {
                ImGui::Checkbox("Sub-Emitter Enabled", &sys.SubEmitterModule.Enabled);
                if (sys.SubEmitterModule.Enabled)
                    ImGui::TextDisabled("Configure sub-emitter entries via scripting");
            }
            if (ImGui::CollapsingHeader("LOD"))
            {
                ImGui::DragFloat("LOD Distance 1", &sys.LODDistance1, 1.0f, 0.0f, 10000.0f);
                ImGui::DragFloat("LOD Max Distance", &sys.LODMaxDistance, 1.0f, 0.0f, 10000.0f);
                constexpr f32 epsilon = 1e-4f;
                sys.LODDistance1 = std::clamp(sys.LODDistance1, 0.0f, std::max(0.0f, sys.LODMaxDistance - epsilon));
            } });

        DrawComponent<TerrainComponent>("Terrain", entity, [](auto& component)
                                        {
            // A file path field that takes effect ONCE, when the edit is
            // finished (issue #1721). What is typed is held here, not in the
            // component: applying each keystroke re-decoded a terrain's maps,
            // rebuilt its layer arrays, re-placed its foliage and logged an
            // unresolvable path for every prefix of the name being typed. An
            // edit that never finishes (the selection changes under it) is
            // dropped, so the stored path and what was built from it cannot
            // come apart. Returns true on the frame the new path is committed.
            const auto pathField = [](const char* label, const std::string& current, std::string& outCommitted)
            {
                static ImGuiID s_Editing = 0;
                static std::string s_Typed;
                const ImGuiID id = ImGui::GetID(label);
                char buf[512]{};
                std::strncpy(buf, (s_Editing == id ? s_Typed : current).c_str(), sizeof(buf) - 1);
                if (ImGui::InputText(label, buf, sizeof(buf)))
                {
                    s_Editing = id;
                    s_Typed = buf;
                }
                if (s_Editing != id)
                    return false;
                if (ImGui::IsItemDeactivatedAfterEdit())
                {
                    s_Editing = 0;
                    if (s_Typed == current)
                        return false;
                    outCommitted = s_Typed;
                    return true;
                }
                if (!ImGui::IsItemActive())
                    s_Editing = 0; // abandoned
                return false;
            };
            std::string committedPath;

            // Heightmap path. A new file, or the same one written again on
            // disk, is a new height field: Regenerate drops the built one so
            // the next tick reads the file. Without it the viewport kept the
            // old ground until the scene was reloaded.
            if (pathField("Heightmap Path", component.m_HeightmapPath, committedPath))
            {
                component.m_HeightmapPath = committedPath;
                component.Regenerate();
            }
            if (!component.m_HeightmapPath.empty())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Reload"))
                    component.Regenerate();
                ImGui::SetItemTooltip("Read the height map file again.");
            }

            // ── Procedural Generation ────────────────────────────────────
            ImGui::Separator();
            ImGui::Text("Procedural Generation");
            if (ImGui::Checkbox("Procedural Enabled", &component.m_ProceduralEnabled))
                component.m_NeedsRebuild = true;

            if (component.m_ProceduralEnabled)
            {
                if (ImGui::DragInt("Seed", &component.m_ProceduralSeed, 1))
                    component.m_NeedsRebuild = true;

                if (int procRes = static_cast<int>(component.m_ProceduralResolution); ImGui::DragInt("Resolution", &procRes, 1, 64, 2048))
                {
                    component.m_ProceduralResolution = static_cast<u32>(procRes);
                    component.m_NeedsRebuild = true;
                }

                if (int procOctaves = static_cast<int>(component.m_ProceduralOctaves); ImGui::DragInt("Octaves", &procOctaves, 1, 1, 12))
                {
                    component.m_ProceduralOctaves = static_cast<u32>(procOctaves);
                    component.m_NeedsRebuild = true;
                }

                if (ImGui::DragFloat("Frequency", &component.m_ProceduralFrequency, 0.1f, 0.1f, 20.0f))
                    component.m_NeedsRebuild = true;
                if (ImGui::DragFloat("Lacunarity", &component.m_ProceduralLacunarity, 0.05f, 1.0f, 4.0f))
                    component.m_NeedsRebuild = true;
                if (ImGui::DragFloat("Persistence", &component.m_ProceduralPersistence, 0.01f, 0.1f, 0.9f))
                    component.m_NeedsRebuild = true;

                // Advanced shaping — defaults are identity, so leaving these alone
                // reproduces the plain-fBm terrain. Changes apply on Regenerate.
                ImGui::TextDisabled("Shaping");
                if (ImGui::DragFloat("Ridge Blend", &component.m_HeightShaping.RidgeBlend, 0.01f, 0.0f, 1.0f))
                    component.m_NeedsRebuild = true;
                ImGui::SetItemTooltip("0 = rolling fBm hills, 1 = sharp ridged mountains");
                if (ImGui::DragFloat("Warp Strength", &component.m_HeightShaping.WarpStrength, 0.005f, 0.0f, 1.0f))
                    component.m_NeedsRebuild = true;
                ImGui::SetItemTooltip("Domain warp — breaks up the grid-aligned look (meandering ridges)");
                if (ImGui::DragFloat("Warp Frequency", &component.m_HeightShaping.WarpFrequency, 0.05f, 0.1f, 16.0f))
                    component.m_NeedsRebuild = true;
                if (int terraceSteps = static_cast<int>(component.m_HeightShaping.TerraceSteps);
                    ImGui::DragInt("Terrace Steps", &terraceSteps, 0.2f, 0, 32))
                {
                    component.m_HeightShaping.TerraceSteps = static_cast<u32>(std::max(0, terraceSteps));
                    component.m_NeedsRebuild = true;
                }
                ImGui::SetItemTooltip("0 = off; quantizes height into flat plateaus (mesa look)");
                if (ImGui::DragFloat("Terrace Sharpness", &component.m_HeightShaping.TerraceSharpness, 0.01f, 0.0f, 0.99f))
                    component.m_NeedsRebuild = true;
                if (ImGui::DragFloat("Height Exponent", &component.m_HeightShaping.HeightExponent, 0.02f, 0.1f, 6.0f))
                    component.m_NeedsRebuild = true;
                ImGui::SetItemTooltip(">1 flattens lowlands and sharpens peaks (islands / deep valleys)");
                if (ImGui::DragFloat("Island Falloff", &component.m_HeightShaping.IslandFalloff, 0.01f, 0.0f, 1.0f))
                    component.m_NeedsRebuild = true;
                ImGui::SetItemTooltip("0 = off. Radial mask driving the tile border down to the base height, so the tile edge is a shoreline instead of a cliff.");
                if (ImGui::DragFloat("Island Falloff Radius", &component.m_HeightShaping.IslandFalloffRadius, 0.005f, 0.0f, 0.5f))
                    component.m_NeedsRebuild = true;
                ImGui::SetItemTooltip("Normalized radius the mask starts falling at. Smaller = a smaller island in the same tile.");

                // Hydraulic-erosion generation post-pass. 0 = off; each iteration
                // is one full droplet pass over the field. Deterministic in Seed.
                // Applies on Regenerate, like the other procedural params.
                if (ImGui::DragInt("Erosion Iterations", &component.m_ProceduralErosionIterations, 0.2f, 0, 64))
                {
                    component.m_ProceduralErosionIterations = std::clamp(component.m_ProceduralErosionIterations, 0, 64);
                    component.m_NeedsRebuild = true;
                }
                ImGui::SetItemTooltip("0 = off; carves drainage channels / talus slopes (CPU, runs once on Regenerate)");

                if (ImGui::Button("Randomize Seed"))
                {
                    component.m_ProceduralSeed = RandomUtils::Int32(0, std::numeric_limits<i32>::max());
                    component.m_TerrainData = nullptr;
                    component.m_NeedsRebuild = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Regenerate"))
                {
                    component.m_TerrainData = nullptr;
                    component.m_NeedsRebuild = true;
                }
            }

            // World dimensions
            ImGui::DragFloat("World Size X", &component.m_WorldSizeX, 1.0f, 1.0f, 16384.0f);
            ImGui::DragFloat("World Size Z", &component.m_WorldSizeZ, 1.0f, 1.0f, 16384.0f);
            ImGui::DragFloat("Height Scale", &component.m_HeightScale, 0.5f, 0.0f, 1024.0f);

            // LOD / Tessellation settings
            ImGui::Separator();
            ImGui::Text("LOD & Tessellation");
            if (ImGui::Checkbox("Tessellation Enabled", &component.m_TessellationEnabled))
                component.m_NeedsRebuild = true;
            ImGui::DragFloat("Target Triangle Size (px)", &component.m_TargetTriangleSize, 0.5f, 1.0f, 64.0f);
            ImGui::DragFloat("Morph Region", &component.m_MorphRegion, 0.01f, 0.0f, 1.0f);

            // ── Material Layers ──────────────────────────────────────────
            ImGui::Separator();
            ImGui::Text("Material Layers");

            // Create material if it doesn't exist
            if (!component.m_Material)
            {
                if (ImGui::Button("Create Material"))
                {
                    component.m_Material = Ref<TerrainMaterial>::Create();
                    component.m_MaterialNeedsRebuild = true;
                }
            }
            else
            {
                auto& mat = component.m_Material;

                // Splatmap paths
                {
                    if (pathField("Splatmap 0", mat->GetSplatmapPath(0).ToStdString(), committedPath))
                    {
                        mat->SetSplatmapPath(0, committedPath.c_str());
                        component.m_MaterialNeedsRebuild = true;
                    }
                    if (pathField("Splatmap 1", mat->GetSplatmapPath(1).ToStdString(), committedPath))
                    {
                        mat->SetSplatmapPath(1, committedPath.c_str());
                        component.m_MaterialNeedsRebuild = true;
                    }

                    // The macro map: a per-terrain tint (RGB, 128 = neutral)
                    // and dryness (alpha, 255 = dry) over the whole terrain.
                    if (pathField("Macro Map", mat->GetMacroMapPath().ToStdString(), committedPath))
                    {
                        mat->SetMacroMapPath(committedPath.c_str());
                        component.m_MaterialNeedsRebuild = true;
                    }

                    // The resolution every layer texture is resampled to. A
                    // power of two; the material clamps and rounds what it is
                    // given, so the combo only offers valid values.
                    const u32 layerResolution = mat->GetLayerResolution();
                    if (ImGui::BeginCombo("Layer Resolution", std::to_string(layerResolution).c_str()))
                    {
                        for (u32 option = TerrainMaterial::kMinLayerResolution;
                             option <= TerrainMaterial::kMaxLayerResolution; option *= 2u)
                        {
                            const bool selected = (option == layerResolution);
                            if (ImGui::Selectable(std::to_string(option).c_str(), selected) && !selected)
                            {
                                mat->SetLayerResolution(option);
                                component.m_MaterialNeedsRebuild = true;
                            }
                            if (selected)
                                ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                }

                // Layer list
                u32 layerCount = mat->GetLayerCount();
                for (u32 i = 0; i < layerCount; ++i)
                {
                    ImGui::PushID(static_cast<int>(i));
                    auto& layer = mat->GetLayer(i);

                    bool layerOpen = ImGui::TreeNodeEx(
                        layer.Name.GetData(),
                        ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_DefaultOpen);

                    // Remove button on same line
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20.0f);
                    if (ImGui::SmallButton("X"))
                    {
                        mat->RemoveLayer(i);
                        component.m_MaterialNeedsRebuild = true;
                        if (layerOpen) ImGui::TreePop();
                        ImGui::PopID();
                        break;
                    }

                    if (layerOpen)
                    {
                        char nameBuf[128]{};
                        std::strncpy(nameBuf, layer.Name.GetData(), sizeof(nameBuf) - 1);
                        if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf)))
                            layer.Name = nameBuf;

                        if (pathField("Albedo", layer.AlbedoPath.ToStdString(), committedPath))
                        {
                            layer.AlbedoPath = committedPath.c_str();
                            component.m_MaterialNeedsRebuild = true;
                        }
                        if (pathField("Normal", layer.NormalPath.ToStdString(), committedPath))
                        {
                            layer.NormalPath = committedPath.c_str();
                            component.m_MaterialNeedsRebuild = true;
                        }
                        if (pathField("ARM", layer.ARMPath.ToStdString(), committedPath))
                        {
                            layer.ARMPath = committedPath.c_str();
                            component.m_MaterialNeedsRebuild = true;
                        }

                        ImGui::DragFloat("Tiling", &layer.TilingScale, 0.1f, 0.1f, 4096.0f);
                        ImGui::SetItemTooltip("Repeats of the layer textures across the whole tile.");
                        ImGui::DragFloat("Blend Sharpness", &layer.HeightBlendSharpness, 0.1f, 0.1f, 32.0f);
                        ImGui::DragFloat("Triplanar Sharpness", &layer.TriplanarSharpness, 0.1f, 1.0f, 32.0f);
                        ImGui::DragFloat("Ledge Height", &layer.LedgeHeight, 0.1f, 0.0f, 60.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
                        ImGui::SetItemTooltip("Rock only: metres between horizontal ledges. 0 = none. The tallest layer's height counts for all.");
                        // These three are baked into the layer arrays, so an edit takes a
                        // rebuild; on release, because a rebuild decodes every layer's files.
                        ImGui::ColorEdit3("Base Color", &layer.BaseColor.x);
                        component.m_MaterialNeedsRebuild |= ImGui::IsItemDeactivatedAfterEdit();
                        ImGui::SetItemTooltip("Multiplies the albedo texture; without one it is the layer's colour.");
                        const bool hasARM = !layer.ARMPath.IsEmpty();
                        ImGui::BeginDisabled(hasARM);
                        const char* const armTooltip = hasARM ? "The ARM texture supplies this value."
                                                              : "Used while no ARM texture is assigned.";
                        ImGui::DragFloat("Roughness", &layer.Roughness, 0.01f, 0.0f, 1.0f);
                        component.m_MaterialNeedsRebuild |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("%s", armTooltip);
                        ImGui::DragFloat("Metallic", &layer.Metallic, 0.01f, 0.0f, 1.0f);
                        component.m_MaterialNeedsRebuild |= ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("%s", armTooltip);
                        ImGui::EndDisabled();

                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }

                // Add layer button
                if (layerCount < MAX_TERRAIN_LAYERS)
                {
                    if (ImGui::Button("+ Add Layer"))
                    {
                        TerrainLayer newLayer;
                        newLayer.Name = "Layer " + std::to_string(layerCount);
                        mat->AddLayer(newLayer);
                        component.m_MaterialNeedsRebuild = true;
                    }
                }

                // Build / Rebuild materials button
                if (ImGui::Button("Build Materials"))
                {
                    component.m_MaterialNeedsRebuild = true;
                }

                if (mat->IsBuilt())
                {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.3f, 0.8f, 0.3f, 1.0f), "Built (%u layers)", layerCount);
                }
            }

            // ── Auto-Material (height/slope rules) ───────────────────────
            // Generates the splatmap from rules so procedurally generated terrain
            // comes out textured (sand → grass → rock → snow) instead of a single
            // flat layer. Each rule maps a height band × slope band onto a layer.
            ImGui::Separator();
            ImGui::Text("Auto-Material");
            if (ImGui::Checkbox("Auto Material from Rules", &component.m_AutoMaterial))
                component.m_AutoSplatNeedsRebuild = true;

            if (component.m_AutoMaterial)
            {
                if (int splatRes = static_cast<int>(component.m_SplatmapGenResolution);
                    ImGui::DragInt("Splatmap Resolution", &splatRes, 1.0f, 64, 2048))
                {
                    component.m_SplatmapGenResolution = static_cast<u32>(std::clamp(splatRes, 64, 2048));
                    component.m_AutoSplatNeedsRebuild = true;
                }

                // One-click sand/grass/rock/snow biome: create the layers and the
                // matching rules so the terrain is textured immediately.
                if (ImGui::Button("Apply Default Biome Preset"))
                {
                    if (!component.m_Material)
                        component.m_Material = Ref<TerrainMaterial>::Create();
                    while (component.m_Material->GetLayerCount() > 0)
                        component.m_Material->RemoveLayer(0);
                    for (const auto& layer : TerrainGenerator::MakeDefaultLayers())
                        component.m_Material->AddLayer(layer);
                    component.m_LayerRules = TerrainGenerator::MakeDefaultRules();
                    component.m_MaterialNeedsRebuild = true;
                    component.m_AutoSplatNeedsRebuild = true;
                }

                for (sizet i = 0; i < component.m_LayerRules.Num(); ++i)
                {
                    ImGui::PushID(static_cast<int>(2000 + i));
                    auto& rule = component.m_LayerRules[i];

                    std::string label = "Rule " + std::to_string(i) + " -> Layer " + std::to_string(rule.LayerIndex);
                    bool ruleOpen = ImGui::TreeNodeEx(label.c_str(),
                                                      ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_DefaultOpen);

                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20.0f);
                    if (ImGui::SmallButton("X"))
                    {
                        component.m_LayerRules.RemoveAt(i, 1, EAllowShrinking::No);
                        component.m_AutoSplatNeedsRebuild = true;
                        if (ruleOpen)
                            ImGui::TreePop();
                        ImGui::PopID();
                        break;
                    }

                    if (ruleOpen)
                    {
                        if (int li = static_cast<int>(rule.LayerIndex);
                            ImGui::DragInt("Layer Index", &li, 0.1f, 0, static_cast<int>(MAX_TERRAIN_LAYERS) - 1))
                        {
                            rule.LayerIndex = static_cast<u32>(std::clamp(li, 0, static_cast<int>(MAX_TERRAIN_LAYERS) - 1));
                            component.m_AutoSplatNeedsRebuild = true;
                        }
                        if (ImGui::DragFloatRange2("Height [0,1]", &rule.MinHeight, &rule.MaxHeight, 0.005f, 0.0f, 1.0f))
                            component.m_AutoSplatNeedsRebuild = true;
                        if (ImGui::DragFloat("Height Blend", &rule.HeightBlend, 0.005f, 0.0f, 0.5f))
                            component.m_AutoSplatNeedsRebuild = true;
                        if (ImGui::DragFloatRange2("Slope (deg)", &rule.MinSlopeDeg, &rule.MaxSlopeDeg, 0.5f, 0.0f, 90.0f))
                            component.m_AutoSplatNeedsRebuild = true;
                        if (ImGui::DragFloat("Slope Blend (deg)", &rule.SlopeBlend, 0.2f, 0.0f, 45.0f))
                            component.m_AutoSplatNeedsRebuild = true;
                        if (ImGui::DragFloat("Slope Noise (deg)", &rule.SlopeNoiseDeg, 0.1f, 0.0f, 45.0f))
                            component.m_AutoSplatNeedsRebuild = true;
                        if (ImGui::DragFloat("Strength", &rule.Strength, 0.02f, 0.0f, 4.0f))
                            component.m_AutoSplatNeedsRebuild = true;
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }

                if (ImGui::Button("+ Add Rule"))
                {
                    component.m_LayerRules.Add(TerrainLayerRule{});
                    component.m_AutoSplatNeedsRebuild = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Generate Splatmap Now"))
                    component.m_AutoSplatNeedsRebuild = true;
            }

            // Rebuild button
            if (ImGui::Button("Rebuild Terrain"))
                component.m_NeedsRebuild = true;

            // ── Streaming Settings ───────────────────────────────────────
            ImGui::Separator();
            ImGui::Text("Streaming");
            if (ImGui::Checkbox("Streaming Enabled", &component.m_StreamingEnabled))
                component.m_NeedsRebuild = true;

            if (component.m_StreamingEnabled)
            {
                char tileDirBuf[256]{};
                std::strncpy(tileDirBuf, component.m_TileDirectory.c_str(), sizeof(tileDirBuf) - 1);
                if (ImGui::InputText("Tile Directory", tileDirBuf, sizeof(tileDirBuf)))
                {
                    component.m_TileDirectory = tileDirBuf;
                    component.m_NeedsRebuild = true;
                }

                char tilePatBuf[128]{};
                std::strncpy(tilePatBuf, component.m_TileFilePattern.c_str(), sizeof(tilePatBuf) - 1);
                if (ImGui::InputText("Tile File Pattern", tilePatBuf, sizeof(tilePatBuf)))
                {
                    component.m_TileFilePattern = tilePatBuf;
                    component.m_NeedsRebuild = true;
                }

                if (ImGui::DragFloat("Tile World Size", &component.m_TileWorldSize, 1.0f, 32.0f, 4096.0f))
                    component.m_NeedsRebuild = true;

                if (int tileRes = static_cast<int>(component.m_TileResolution); ImGui::DragInt("Tile Resolution", &tileRes, 1, 65, 2049))
                {
                    component.m_TileResolution = static_cast<u32>(tileRes);
                    component.m_NeedsRebuild = true;
                }

                if (int loadRadius = static_cast<int>(component.m_StreamingLoadRadius); ImGui::DragInt("Load Radius (tiles)", &loadRadius, 1, 1, 10))
                {
                    component.m_StreamingLoadRadius = static_cast<u32>(loadRadius);
                    component.m_NeedsRebuild = true;
                }

                if (int maxTiles = static_cast<int>(component.m_StreamingMaxTiles); ImGui::DragInt("Max Loaded Tiles", &maxTiles, 1, 1, 100))
                {
                    component.m_StreamingMaxTiles = static_cast<u32>(maxTiles);
                    component.m_NeedsRebuild = true;
                }

                // Streaming runtime info
                if (component.m_Streamer)
                {
                    ImGui::Separator();
                    ImGui::Text("Loaded Tiles: %u", component.m_Streamer->GetLoadedTileCount());
                    ImGui::Text("Loading: %u", component.m_Streamer->GetLoadingTileCount());
                }
            }

            // ── Adaptive Virtual Texturing (issue #715) ──────────
            //
            // The residency / request read-outs below are acceptance criterion 3
            // of the issue, and they are the only way to tell the two failure
            // modes apart from the viewport: "the cache is thrashing" (resident
            // pinned at the tile count with evictions climbing every frame) looks
            // exactly like "the bake budget is too small" (requests deferred
            // climbing while evictions stay flat) if all you can see is a blurry
            // terrain.
            ImGui::Separator();
            ImGui::Text("Virtual Texturing");
            ImGui::Checkbox("VT Enabled", &component.m_VirtualTextureEnabled);
            if (component.m_StreamingEnabled && component.m_VirtualTextureEnabled)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                                   "Streamed terrain keeps the splat path (slice 1 is single-tile).");
            }

            if (component.m_VirtualTextureEnabled)
            {
                // Powers of two — TerrainVirtualTextureConfig::Sanitize() rounds
                // DOWN, so the slider steps are shown as such rather than letting
                // the user pick a value that silently becomes a different one.
                auto powerOfTwoDrag = [](const char* label, u32& value, u32 lo, u32 hi)
                {
                    int exponent = 0;
                    for (u32 v = value; v > 1u; v >>= 1u)
                        ++exponent;
                    int loExp = 0;
                    for (u32 v = lo; v > 1u; v >>= 1u)
                        ++loExp;
                    int hiExp = 0;
                    for (u32 v = hi; v > 1u; v >>= 1u)
                        ++hiExp;
                    if (ImGui::SliderInt(label, &exponent, loExp, hiExp, "%d"))
                    {
                        value = 1u << static_cast<u32>(exponent);
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("= %u", value);
                };

                powerOfTwoDrag("VT Pages (log2)", component.m_VTVirtualPagesWide, 2u, 4096u);
                powerOfTwoDrag("VT Page Texels (log2)", component.m_VTPageTexels, 8u, 1024u);

                // Minimum 1: the border is the only thing keeping a linear tap at a
                // page edge from reading the neighbouring cache tile.
                if (int border = static_cast<int>(component.m_VTBorderTexels);
                    ImGui::DragInt("VT Border Texels", &border, 1, 1, 32))
                {
                    component.m_VTBorderTexels = static_cast<u32>(border);
                }
                if (int tiles = static_cast<int>(component.m_VTCacheTilesWide);
                    ImGui::DragInt("VT Cache Tiles (per side)", &tiles, 1, 2, 256))
                {
                    component.m_VTCacheTilesWide = static_cast<u32>(tiles);
                }
                if (int bakes = static_cast<int>(component.m_VTMaxTileBakesPerFrame);
                    ImGui::DragInt("VT Bakes / Frame", &bakes, 1, 1, 64))
                {
                    component.m_VTMaxTileBakesPerFrame = static_cast<u32>(bakes);
                }

                // ── Slices 3+4: adaptive images, compressed tiles ──
                ImGui::Checkbox("VT Adaptive Images", &component.m_VTAdaptiveEnabled);
                if (component.m_VTAdaptiveEnabled)
                {
                    powerOfTwoDrag("VT Sectors (log2)", component.m_VTSectorsWide, 1u, 8u);
                    powerOfTwoDrag("VT Max Image Pages (log2)", component.m_VTMaxImagePagesWide, 1u,
                                   component.m_VTVirtualPagesWide);
                }
                ImGui::Checkbox("VT Trilinear", &component.m_VTTrilinearEnabled);
                ImGui::Checkbox("VT BC7 Cache", &component.m_VTCompressedCache);

                if (component.m_VirtualTexture)
                {
                    const auto& vt = *component.m_VirtualTexture;
                    const auto& stats = vt.GetStats();
                    const auto& cfg = vt.GetConfig();

                    ImGui::Separator();
                    ImGui::Text("VT status: %s", vt.IsReadyForShading() ? "shading" : "warming up");
                    // Squared rather than "W x H": the virtual image is square by
                    // construction (one VirtualPagesWide, one PageTexels), so there
                    // is no height to print — and printing the same accessor twice
                    // reads like a copy-paste bug even when it is not.
                    ImGui::Text("Virtual texels: %llu^2",
                                static_cast<unsigned long long>(cfg.VirtualTexelsWide()));
                    ImGui::Text("Cache residency: %u / %u tiles", stats.m_ResidentTiles, stats.m_CacheTileCount);
                    ImGui::Text("Pages requested: %u (from %u feedback texels)", stats.m_PagesRequested,
                                stats.m_FeedbackTexelsWritten);
                    ImGui::Text("Tiles baked: %u this frame, %u total", stats.m_TilesBakedThisFrame,
                                stats.m_TilesBakedTotal);
                    ImGui::Text("Requests deferred to a later frame: %u", stats.m_BudgetStarvedRequests);
                    if (stats.m_WorkingSetExceedsCache)
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                                           "Working set exceeds the cache — raise VT Cache Tiles.");
                    }
                    ImGui::Text("Evictions: %u", stats.m_EvictionsTotal);
                    ImGui::Text("Readbacks in flight: %u", stats.m_ReadbackSlotsInFlight);
                    ImGui::Text("GPU memory: %.1f MB cache (%s) + %.2f MB indirection",
                                static_cast<f64>(stats.m_CacheBytes) / (1024.0 * 1024.0),
                                stats.m_CacheCompressed ? "BC7" : "RGBA8",
                                static_cast<f64>(stats.m_IndirectionBytes) / (1024.0 * 1024.0));

                    // ── Adaptive images (#715) ────────────────────
                    if (cfg.AdaptiveEnabled)
                    {
                        ImGui::Separator();
                        ImGui::Text("Sectors ready: %u / %u", stats.m_SectorsReady, stats.m_SectorCount);
                        const u64 atlasTotal = static_cast<u64>(cfg.VirtualPagesWide) * cfg.VirtualPagesWide;
                        const f64 atlasPct =
                            atlasTotal > 0 ? 100.0 * static_cast<f64>(stats.m_AtlasPagesAllocated) / atlasTotal : 0.0;
                        ImGui::Text("Atlas: %u of %llu pages allocated (%.1f%%)", stats.m_AtlasPagesAllocated,
                                    static_cast<unsigned long long>(atlasTotal), atlasPct);
                        ImGui::Text("Image resizes: %u (%u pages remapped, %u dropped on shrink)",
                                    stats.m_ImageResizesTotal, stats.m_PagesRemappedTotal,
                                    stats.m_PagesDroppedOnShrink);
                        if (stats.m_ImageAllocFailures > 0)
                        {
                            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                                               "Atlas full %u times — sectors kept their old size.",
                                               stats.m_ImageAllocFailures);
                        }
                        ImGui::Text("Stale feedback texels (last analysis): %u", stats.m_StaleFeedbackTexels);
                    }
                    if (stats.m_CacheCompressed)
                    {
                        ImGui::Text("Tiles BC7-compressed: %u total", stats.m_TilesCompressedTotal);
                    }

                    // ── Indirection publishing (#715) ─────────────
                    //
                    // Both halves of the A/B, side by side. The publish only
                    // happens on frames where residency changed, so the rate is
                    // as much of the cost as the per-publish time is — printing
                    // one without the other invites reading a 0.4 ms figure as
                    // a per-frame cost when it is a once-every-N-frames one.
                    ImGui::Separator();
                    const f64 publishRate =
                        stats.m_FramesUpdated > 0
                            ? (100.0 * static_cast<f64>(stats.m_IndirectionPublishes) / stats.m_FramesUpdated)
                            : 0.0;
                    ImGui::Text("Indirection publishes: %u of %u frames (%.1f%%), %u full rebuilds",
                                stats.m_IndirectionPublishes, stats.m_FramesUpdated, publishRate,
                                stats.m_IndirectionFullRebuilds);
                    ImGui::Text("Last publish: %u texels stamped, %u re-propagated",
                                stats.m_IndirectionTexelsWritten, stats.m_IndirectionTexelsFilled);
                    // A sample that never resolved prints its REASON, not
                    // "0.0000 ms" (#1337) — the two were the same value here.
                    const auto vtSampleText = [](const GpuTimingSample& sample) -> std::string
                    {
                        if (!sample.IsValid())
                            return std::string(ToString(sample.Status));
                        return std::to_string(sample.GpuMs) + " ms";
                    };
                    const std::string deltaText = vtSampleText(stats.m_IndirectionDelta);
                    const std::string rebuildText = vtSampleText(stats.m_IndirectionRebuild);
                    ImGui::Text("Indirection GPU (best sample): %s delta / %s rebuild", deltaText.c_str(),
                                rebuildText.c_str());

                    // The checkbox and OLO_TERRAIN_VT_FULL_REBUILD are one
                    // switch, not two: the lever registry IS the state, so a
                    // session started with the environment variable shows the
                    // box already ticked instead of silently disagreeing with
                    // it.
                    bool forceRebuild = Levers::TerrainVtFullRebuild();
                    if (ImGui::Checkbox("Force full indirection rebuild (A/B)", &forceRebuild))
                    {
                        Levers::SetTerrainVtFullRebuild(forceRebuild);
                    }
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("Publishes through slice 1's whole-map rebuild instead of the delta.\n"
                                          "The two are required to produce the same map, so the frame must not\n"
                                          "change — only the 'rebuild' timing above should.\n"
                                          "Same switch as OLO_TERRAIN_VT_FULL_REBUILD / olo_cvar_set.");
                    }

                    if (ImGui::Button("Rebake VT Cache"))
                    {
                        component.m_VirtualTexture->Invalidate();
                    }
                }
            }

            // ── Voxel Override Settings ───────────────────────────────────
            ImGui::Separator();
            ImGui::Text("Voxel Override (Caves/Overhangs)");
            ImGui::Checkbox("Voxel Enabled", &component.m_VoxelEnabled);

            if (component.m_VoxelEnabled)
            {
                ImGui::DragFloat("Voxel Size", &component.m_VoxelSize, 0.1f, 0.25f, 4.0f, "%.2f");

                // Mesher selection (issue #727). Not a quality slider — the two
                // produce different silhouettes on purpose.
                {
                    static const char* kMesherNames[] = { "Marching Cubes (smooth)", "Greedy Cubic (blocky)" };
                    int mesherIndex = static_cast<int>(component.m_VoxelMesher);
                    // The scene tick re-meshes every chunk when the mesher changes,
                    // however it changed (here, undo, MCP or a script).
                    if (ImGui::Combo("Voxel Mesher", &mesherIndex, kMesherNames, IM_ARRAYSIZE(kMesherNames)))
                        component.m_VoxelMesher = static_cast<VoxelMesherKind>(mesherIndex);
                }

                if (component.m_VoxelOverride)
                {
                    ImGui::Text("Voxel Chunks: %u", component.m_VoxelOverride->GetChunkCount());
                    if (component.m_VoxelMesher == VoxelMesherKind::GreedyCubic)
                    {
                        const u32 chunkCount = component.m_VoxelQuadMeshes
                                                   ? static_cast<u32>(component.m_VoxelQuadMeshes->GetMeshes().size())
                                                   : 0u;
                        const u32 quadCount = component.m_VoxelQuadMeshes ? component.m_VoxelQuadMeshes->GetQuadCount() : 0u;
                        const u32 triangleCount = component.m_VoxelQuadMeshes ? component.m_VoxelQuadMeshes->GetTriangleCount() : 0u;
                        ImGui::Text("Quad Meshes: %u", chunkCount);
                        ImGui::Text("Merged Quads: %u", quadCount);
                        ImGui::Text("Triangles: %u", triangleCount);
                        if (component.m_VoxelQuadMeshes && component.m_VoxelQuadMeshes->HasPendingWork())
                        {
                            ImGui::TextUnformatted("Meshing... (background)");
                        }
                    }
                    else
                    {
                        ImGui::Text("Voxel Meshes: %u", static_cast<u32>(component.m_VoxelMeshes.size()));
                    }
                }
            }

            // Runtime info
            if (component.m_ChunkManager)
            {
                ImGui::Separator();
                ImGui::Text("Chunks: %u", component.m_ChunkManager->GetTotalChunks());
                if (component.m_TessellationEnabled)
                {
                    ImGui::Text("Visible (LOD): %u",
                        static_cast<u32>(component.m_ChunkManager->GetSelectedChunks().Num()));
                    ImGui::Text("Quadtree Nodes: %u",
                        component.m_ChunkManager->GetQuadtree().GetNodeCount());
                }
            } });

        DrawComponent<FoliageComponent>("Foliage", entity, [entity](auto& component)
                                        {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::Separator();
                ImGui::Text("Layers: %u", static_cast<u32>(component.m_Layers.Num()));

                // Canonical instance census (issue #1230). Read-only: this is
                // runtime state owned by the renderer, not authored data, so it
                // adds nothing to the serialized component. Without it the only
                // way to see that a layer's impostor never baked was to notice
                // one line in OloEngine.log.
                if (component.m_Renderer)
                {
                    const auto& census = component.m_Renderer->GetInstanceRegistry().GetCensus();
                    ImGui::Text("Instances: %u in %u spatial groups",
                                census.m_CanonicalInstances, census.m_SpatialGroups);
                    ImGui::Text("  cards %u | meshes %u | impostors %u | undrawable %u",
                                census.m_MeshCardInstances, census.m_AuthoredMeshInstances,
                                census.m_ImpostorInstances, census.m_UnsupportedInstances);
                    ImGui::SetItemTooltip(
                        "How each plant is represented UP CLOSE. A layer counted under 'meshes' "
                        "still hands over to its card or impostor beyond Mesh View Distance.");
                    if (census.m_UnsupportedVariants > 0)
                    {
                        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                                           "  %u layer(s) did not get the representation they asked for",
                                           census.m_UnsupportedVariants);
                        ImGui::SetItemTooltip(
                            "Either the impostor atlas failed to bake, or the authored plant mesh "
                            "would not load — usually a missing or unreadable Mesh Path. The layer "
                            "falls back to its flat billboard card. See OloEngine.log for which, "
                            "per layer, by name.");
                    }
                }

                if (ImGui::Button("+ Add Layer"))
                {
                    FoliageLayer newLayer;
                    newLayer.Name = "Layer " + std::to_string(component.m_Layers.Num());
                    component.m_Layers.Add(newLayer);
                    component.m_NeedsRebuild = true;
                }

                // One-click vegetation: emit foliage layers that match this
                // entity's terrain auto-material rules (the same height/slope
                // rules that paint the splatmap), so a generated world is
                // vegetated without hand-authoring each layer. Falls back to the
                // default sand/grass/rock/snow biome when no terrain rules exist.
                ImGui::SameLine();
                if (ImGui::Button("Generate from Terrain Rules"))
                {
                    TArray<FoliageLayer> generated;
                    if (entity.HasComponent<TerrainComponent>())
                    {
                        const auto& terrain = entity.GetComponent<TerrainComponent>();
                        generated = terrain.m_LayerRules.IsEmpty()
                                        ? TerrainGenerator::MakeDefaultFoliageLayers()
                                        : TerrainGenerator::MakeFoliageLayersFromRules(terrain.m_LayerRules);
                    }
                    else
                    {
                        generated = TerrainGenerator::MakeDefaultFoliageLayers();
                    }
                    component.m_Layers = std::move(generated);
                    component.m_NeedsRebuild = true;
                }
                ImGui::SetItemTooltip(
                    "Replace layers with vegetation matching the terrain's auto-material rules "
                    "(grass + wildflowers on grass, dune grass on sand). Requires Auto-Material "
                    "splatmaps for per-channel masking.");

                i32 removeIdx = -1;
                for (sizet i = 0; i < component.m_Layers.Num(); ++i)
                {
                    auto& layer = component.m_Layers[i];
                    ImGui::PushID(static_cast<int>(i));

                    bool layerOpen = ImGui::TreeNodeEx(layer.Name.GetData(),
                        ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_Framed);

                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
                    if (ImGui::SmallButton("Remove"))
                    {
                        removeIdx = static_cast<i32>(i);
                    }

                    if (layerOpen)
                    {
                        char nameBuf[128];
                        std::strncpy(nameBuf, layer.Name.GetData(), sizeof(nameBuf) - 1);
                        nameBuf[sizeof(nameBuf) - 1] = '\0';
                        if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf)))
                        {
                            layer.Name = nameBuf;
                        }
                        ImGui::Checkbox("Layer Enabled", &layer.Enabled);
                        ImGui::Checkbox("Cast Shadows", &layer.CastShadows);
                        if (ImGui::IsItemHovered())
                        {
                            ImGui::SetTooltip("Draw this layer into the shadow maps. It receives shadows either way,\n"
                                              "so off only drops the plants' shadows on each other and the ground --\n"
                                              "on a dense lawn, most of the shadow pass (#1533).");
                        }

                        // Paths
                        char meshBuf[256];
                        std::strncpy(meshBuf, layer.MeshPath.GetData(), sizeof(meshBuf) - 1);
                        meshBuf[sizeof(meshBuf) - 1] = '\0';
                        if (ImGui::InputText("Mesh Path", meshBuf, sizeof(meshBuf)))
                        {
                            layer.MeshPath = meshBuf;
                            component.m_NeedsRebuild = true;
                        }
                        ImGui::SetItemTooltip(
                            "The authored plant mesh. Rendered as real geometry up close (issue "
                            "#1233) and baked into the octahedral impostor atlas for distance. "
                            "Author it base-at-origin and one unit tall: both paths scale it by "
                            "the instance's height, and a mesh at any other size is drawn at the "
                            "wrong size in both. A path that will not load is reported in "
                            "OloEngine.log and the layer draws its flat card everywhere.");

                        char albedoBuf[256];
                        std::strncpy(albedoBuf, layer.AlbedoPath.GetData(), sizeof(albedoBuf) - 1);
                        albedoBuf[sizeof(albedoBuf) - 1] = '\0';
                        if (ImGui::InputText("Albedo Path", albedoBuf, sizeof(albedoBuf)))
                        {
                            layer.AlbedoPath = albedoBuf;
                            component.m_NeedsRebuild = true;
                        }

                        // Authored-mesh near field (issue #1233). Kept beside the
                        // Mesh Path it depends on rather than down with the LOD
                        // distances: with no mesh assigned these do nothing, and
                        // an author reading them out of context would take them
                        // for the card's own fade.
                        if (!layer.MeshPath.IsEmpty())
                        {
                            if (ImGui::Checkbox("Render Authored Mesh", &layer.UseAuthoredMesh))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "Draw the Mesh Path's real geometry up close. Off leaves the layer "
                                "on its flat card at every distance, which is the cheaper look for "
                                "ground cover; the impostor bake is unaffected either way.");

                            if (layer.UseAuthoredMesh)
                            {
                                if (ImGui::DragFloat("Mesh View Distance", &layer.MeshViewDistance, 0.5f, 0.0f, 500.0f))
                                {
                                    layer.MeshFadeStartDistance =
                                        std::min(layer.MeshFadeStartDistance, layer.MeshViewDistance);
                                    component.m_NeedsRebuild = true;
                                }
                                ImGui::SetItemTooltip("Beyond this the mesh has fully handed over to the card / impostor.");
                                if (ImGui::DragFloat("Mesh Fade Start", &layer.MeshFadeStartDistance, 0.5f, 0.0f,
                                                     layer.MeshViewDistance))
                                    component.m_NeedsRebuild = true;
                                ImGui::SetItemTooltip(
                                    "Where the hand-over begins. The mesh and the card share this band and "
                                    "split the pixels between them across it, so neither pops.");

                                // The middle level (issue #2093).
                                char middleBuf[256];
                                std::strncpy(middleBuf, layer.MiddleMeshPath.GetData(), sizeof(middleBuf) - 1);
                                middleBuf[sizeof(middleBuf) - 1] = '\0';
                                if (ImGui::InputText("Middle Mesh Path", middleBuf, sizeof(middleBuf)))
                                {
                                    layer.MiddleMeshPath = middleBuf;
                                    component.m_NeedsRebuild = true;
                                }
                                ImGui::SetItemTooltip(
                                    "A coarser mesh of the same plant, drawn between the near mesh and the "
                                    "card or impostor. Same size and origin as Mesh Path. Empty = none.");
                                if (!layer.MiddleMeshPath.IsEmpty() ||
                                    std::ranges::any_of(layer.Kinds, [](const FoliageTreeKind& kind)
                                                        { return !kind.MiddleMeshPath.IsEmpty(); }))
                                {
                                    if (ImGui::DragFloat("Middle Mesh Distance", &layer.MiddleMeshDistance, 0.5f, 0.0f,
                                                         layer.MeshFadeStartDistance))
                                    {
                                        layer.MiddleMeshFadeStartDistance =
                                            std::min(layer.MiddleMeshFadeStartDistance, layer.MiddleMeshDistance);
                                        component.m_NeedsRebuild = true;
                                    }
                                    ImGui::SetItemTooltip(
                                        "Beyond this the near mesh has fully handed over to the middle mesh. It "
                                        "ends before Mesh Fade Start at the latest.");
                                    if (ImGui::DragFloat("Middle Mesh Fade Start", &layer.MiddleMeshFadeStartDistance, 0.5f,
                                                         0.0f, layer.MiddleMeshDistance))
                                        component.m_NeedsRebuild = true;
                                }
                            }
                        }

                        // Tree kinds and the forest's edge (issue #2092).
                        if (ImGui::DragFloat("Forest Edge Width", &layer.ForestEdgeWidth, 0.5f, 0.0f, 500.0f, "%.1f m"))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "How deep the forest's edge is. At the edge a kind's Edge Share applies, this many "
                            "metres inside its Share does. Every layer with a width counts as forest. 0 = no edge.");
                        if (ImGui::TreeNode("Kinds", "Tree Kinds (%d)", layer.Kinds.Num()))
                        {
                            i32 removeKind = -1;
                            for (i32 k = 0; k < layer.Kinds.Num(); ++k)
                            {
                                auto& kind = layer.Kinds[k];
                                ImGui::PushID(k);
                                const auto editText = [&component](const char* label, FString& text)
                                {
                                    char buffer[256];
                                    std::strncpy(buffer, text.GetData(), sizeof(buffer) - 1);
                                    buffer[sizeof(buffer) - 1] = '\0';
                                    if (ImGui::InputText(label, buffer, sizeof(buffer)))
                                    {
                                        text = buffer;
                                        component.m_NeedsRebuild = true;
                                    }
                                };
                                ImGui::SeparatorText(kind.Name.GetData());
                                editText("Kind Name", kind.Name);
                                editText("Kind Mesh", kind.MeshPath);
                                editText("Kind Middle Mesh", kind.MiddleMeshPath);
                                if (ImGui::DragFloat("Share", &kind.Share, 0.005f, 0.0f, 1.0f, "%.3f"))
                                    component.m_NeedsRebuild = true;
                                ImGui::SetItemTooltip("Fraction of the layer's plants inside the forest. The layer's own mesh takes the rest.");
                                if (ImGui::DragFloat("Edge Share", &kind.EdgeShare, 0.005f, 0.0f, 1.0f, "%.3f"))
                                    component.m_NeedsRebuild = true;
                                if (ImGui::DragFloat("Height Scale", &kind.HeightScale, 0.01f, 0.01f, 10.0f, "%.2f"))
                                    component.m_NeedsRebuild = true;
                                if (ImGui::SmallButton("Remove Kind"))
                                    removeKind = k;
                                ImGui::PopID();
                            }
                            if (removeKind >= 0)
                            {
                                layer.Kinds.RemoveAt(removeKind);
                                component.m_NeedsRebuild = true;
                            }
                            if (layer.Kinds.Num() < kMaxFoliageTreeKinds && ImGui::Button("+ Add Kind"))
                            {
                                layer.Kinds.Add(FoliageTreeKind{});
                                component.m_NeedsRebuild = true;
                            }
                            ImGui::TreePop();
                        }

                        ImGui::Separator();
                        ImGui::Text("Placement");

                        if (ImGui::DragFloat("Density", &layer.Density, 0.01f, 0.001f, 100.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragInt("Splatmap Channel", &layer.SplatmapChannel, 1, -1, 7))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragFloat("Min Slope", &layer.MinSlopeAngle, 0.5f, 0.0f, 90.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragFloat("Max Slope", &layer.MaxSlopeAngle, 0.5f, 0.0f, 90.0f))
                            component.m_NeedsRebuild = true;

                        // ── Species habitat (issue #1254) ────────────────────
                        ImGui::SeparatorText("Habitat");
                        ImGui::TextWrapped(
                            "What makes a scatter read as an ecosystem: each species answers "
                            "'would I grow here?' from the terrain, and every gate below is a "
                            "SOFT weight that multiplies with the others, so neighbouring "
                            "species dissolve into each other instead of meeting on a line. "
                            "All of these are off by default, which is how a layer authored "
                            "before this loads.");

                        if (ImGui::DragFloat("Slope Feather", &layer.SlopeFeather, 0.5f, 0.0f, 90.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Degrees of soft edge INWARD from Min/Max Slope. 0 keeps the hard "
                            "cut-off exactly as it was — a zero feather never moves a plant.");

                        if (ImGui::Checkbox("Altitude Band", &layer.UseAltitudeBand))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Gate this species by world-space altitude — a tree line, a valley "
                            "floor. In world units, not normalized heightfield units.");
                        if (layer.UseAltitudeBand)
                        {
                            if (ImGui::DragFloat("Min Altitude", &layer.MinAltitude, 0.25f, -10000.0f, 10000.0f))
                                component.m_NeedsRebuild = true;
                            if (ImGui::DragFloat("Max Altitude", &layer.MaxAltitude, 0.25f, -10000.0f, 10000.0f))
                                component.m_NeedsRebuild = true;
                            if (ImGui::DragFloat("Altitude Feather", &layer.AltitudeFeather, 0.25f, 0.0f, 1000.0f))
                                component.m_NeedsRebuild = true;
                        }

                        if (ImGui::Checkbox("Moisture Band", &layer.UseMoisture))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Gate by a TOPOGRAPHIC moisture proxy: low, flat ground is wet (1), "
                            "high, steep ground is dry (0). Deliberately not a hydrology "
                            "simulation — it is a repeatable number you can band on.");
                        if (layer.UseMoisture)
                        {
                            if (ImGui::DragFloat("Min Moisture", &layer.MinMoisture, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            if (ImGui::DragFloat("Max Moisture", &layer.MaxMoisture, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            if (ImGui::DragFloat("Moisture Feather", &layer.MoistureFeather, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                        }

                        if (ImGui::DragInt("Exclusion Channel", &layer.ExclusionSplatmapChannel, 1, -1, 7))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "An authored splatmap channel that SUPPRESSES this species where it "
                            "is painted — bare rock, a path, a building footprint. Independent "
                            "of Splatmap Channel above, so a layer can want grass AND not want "
                            "rock. -1 disables it.");
                        if (layer.ExclusionSplatmapChannel >= 0)
                        {
                            if (ImGui::DragFloat("Exclusion Threshold", &layer.ExclusionThreshold, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Channel weight at which suppression is total.");
                        }

                        // ── Clumping (issue #1254) ───────────────────────────
                        ImGui::SeparatorText("Clumping");
                        ImGui::TextWrapped(
                            "Plants grow in patches. Clumping can only multiply suitability "
                            "DOWN, so a layer that gains it gets sparser at the same Density — "
                            "raise Density to keep the same count inside the patches.");

                        if (ImGui::DragFloat("Clump Strength", &layer.ClumpStrength, 0.01f, 0.0f, 1.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip("0 is the off switch: the field is never evaluated.");
                        if (layer.ClumpStrength > 0.0f)
                        {
                            if (ImGui::DragFloat("Clump Scale", &layer.ClumpScale, 0.1f, 0.01f, 500.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Roughly one patch across, in world units.");
                            if (ImGui::DragFloat("Cover Radius", &layer.CoverRadius, 0.5f, 0.0f, 500.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "Above 0 the layer grows only this many metres around the camera and "
                                "follows it: for grass far too dense for the whole terrain.");
                            if (ImGui::DragFloat("Clump Falloff", &layer.ClumpFalloff, 0.01f, 0.05f, 16.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Above 1 tightens patches; below 1 diffuses their edges.");
                            if (ImGui::DragFloat("Clump Scale Influence", &layer.ClumpScaleInfluence, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "How much bigger a plant grows in a patch's core than on its "
                                "fringe. This is what stops a clumped layer reading as the same "
                                "plant stamped at varying spacing.");
                            if (ImGui::DragInt("Clump Group", &layer.ClumpGroup, 1, -1, 63))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "-1 is this layer's own field. Two layers sharing a non-negative "
                                "group clump TOGETHER — wildflowers in the same patches as the "
                                "meadow grass, litter under the same trees.");
                        }

                        // ── Ground contact (issue #1254) ─────────────────────
                        ImGui::SeparatorText("Ground Contact");

                        if (ImGui::DragFloat("Ground Offset", &layer.GroundOffset, 0.005f, -5.0f, 5.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip("Constant world-unit offset along Y; positive is up.");
                        if (ImGui::DragFloat("Slope Sink", &layer.SlopeSinkFactor, 0.01f, 0.0f, 4.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "A plant meets the ground at ONE point, its origin, so on a slope "
                            "its downhill half floats. 1 sinks it by the full drop across its "
                            "own half-width, which buries the uphill side instead — and a "
                            "buried side is invisible where a floating one is not.");

                        ImGui::Separator();
                        ImGui::Text("Scale & Height");

                        if (ImGui::DragFloat("Min Scale", &layer.MinScale, 0.01f, 0.01f, 10.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragFloat("Max Scale", &layer.MaxScale, 0.01f, 0.01f, 10.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragFloat("Min Height", &layer.MinHeight, 0.01f, 0.01f, 10.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::DragFloat("Max Height", &layer.MaxHeight, 0.01f, 0.01f, 10.0f))
                            component.m_NeedsRebuild = true;
                        if (ImGui::Checkbox("Random Rotation", &layer.RandomRotation))
                            component.m_NeedsRebuild = true;
                        if (ImGui::Checkbox("Face Downhill", &layer.FaceDownhill))
                            component.m_NeedsRebuild = true;
                        if (ImGui::Checkbox("Follows Forest", &layer.FollowsForest))
                            component.m_NeedsRebuild = true;

                        ImGui::Separator();
                        ImGui::Text("Rendering");

                        ImGui::DragFloat("View Distance", &layer.ViewDistance, 1.0f, 10.0f, 1000.0f);
                        ImGui::DragFloat("Fade Start", &layer.FadeStartDistance, 1.0f, 5.0f, 1000.0f);

                        // LOD transitions + coverage-preserving density (issue #1237).
                        //
                        // Every edit dirties the layer, as the leaf-material sliders
                        // below do: FoliageRenderer copies a layer's render properties
                        // into its LayerRenderData inside GenerateInstances, which Scene
                        // runs only on m_NeedsRebuild -- so a slider that does not set it
                        // moves a number nothing reads until something else happens to
                        // dirty the component. None of these fields feeds the placement
                        // signature, so the rebuild rescatters the layer to exactly the
                        // same positions and no instance id retires.
                        ImGui::Separator();
                        ImGui::Text("LOD Transitions");

                        if (ImGui::DragFloat("Transition Spread", &layer.LodTransitionSpread, 0.25f, 0.0f,
                                             500.0f, "%.1f m"))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "World units the per-plant hand-over distances spread over. Centred on each "
                            "authored threshold, so the layer still hands over where you said ON AVERAGE "
                            "-- it just stops happening to every plant in the same frame, which is the "
                            "ring that sweeps across a meadow as you walk into it. 0 = the old single "
                            "distance, and is the default.");

                        if (ImGui::DragFloat("Hysteresis", &layer.LodHysteresis, 0.005f, 0.0f, 0.5f, "%.3f"))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Fraction of a threshold the band moves to hold the representation a plant "
                            "already has: outward while you walk away, inward while you approach.");

                        if (ImGui::Checkbox("Stochastic Coverage", &layer.LodStochasticCoverage))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Dissolve a partial fade by dither in the passes that cannot blend (the "
                            "deferred G-Buffer and the shadow depth pass) instead of the hard alpha "
                            "cut-off that ends the far field on a line.");

                        if (ImGui::Checkbox("Solid Fade", &layer.LodSolidFade))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Never draw a plant with holes in it. A plant that is thinned out or reaches the "
                            "view distance shrinks away, and the mesh hands over to its card along a line "
                            "that sweeps the plant. Use it where the view has no temporal anti-aliasing: "
                            "there the dither above stays visible as see-through plants.");

                        if (ImGui::Checkbox("Density LOD", &layer.UseDensityLod))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "Thin the layer with distance and grow the survivors by exactly the factor "
                            "that keeps its apparent coverage constant.");

                        if (layer.UseDensityLod)
                        {
                            if (ImGui::DragFloat("Density Start", &layer.DensityLodStartDistance, 0.5f, 0.0f,
                                                 1000.0f, "%.1f m"))
                            {
                                component.m_NeedsRebuild = true;
                                // Pushed up by its own slider only. An
                                // unconditional clamp here ran every frame,
                                // outside any change guard, so it mutated
                                // serialized state without dirtying anything —
                                // an authored End quietly moved on merely
                                // opening the inspector. The End slider's own
                                // minimum keeps the pair ordered from the other
                                // side.
                                layer.DensityLodEndDistance =
                                    std::max(layer.DensityLodEndDistance, layer.DensityLodStartDistance);
                            }
                            if (ImGui::DragFloat("Density End", &layer.DensityLodEndDistance, 0.5f,
                                                 layer.DensityLodStartDistance, 2000.0f, "%.1f m"))
                                component.m_NeedsRebuild = true;
                            if (ImGui::DragFloat("Density Floor", &layer.DensityLodMinFraction, 0.005f,
                                                 OloEngine::FoliageLod::kMinKeepFraction, 1.0f, "%.3f"))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Never thins past this fraction: the far field is what "
                                                  "gives a hill its treeline.");
                            if (ImGui::DragFloat("Thin-out Fade", &layer.DensityLodFadeFraction, 0.005f, 0.0f,
                                                 1.0f, "%.3f"))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Width, on the per-plant hash axis, of the ramp a plant "
                                                  "dims out over. 0 makes thinning a hard per-plant "
                                                  "switch, which pops.");
                            if (ImGui::DragFloat("Max Grow", &layer.DensityLodMaxScale, 0.01f, 1.0f, 8.0f,
                                                 "%.2fx"))
                                component.m_NeedsRebuild = true;

                            // What the cap actually costs, shown rather than left to be
                            // discovered in a capture. At the floor the compensation needed
                            // is 1/sqrt(effective keep); clamped below that the layer
                            // genuinely thins, and the author should know by how much.
                            OloEngine::FoliageLod::Params authored;
                            authored.Enabled = layer.UseDensityLod;
                            authored.StochasticCoverage = layer.LodStochasticCoverage;
                            authored.SolidFade = layer.LodSolidFade;
                            authored.Start = layer.DensityLodStartDistance;
                            authored.End = layer.DensityLodEndDistance;
                            authored.MinFraction = layer.DensityLodMinFraction;
                            authored.FadeFraction = layer.DensityLodFadeFraction;
                            authored.MaxScale = layer.DensityLodMaxScale;
                            authored.TransitionSpread = layer.LodTransitionSpread;
                            authored.Hysteresis = layer.LodHysteresis;
                            const auto sane = OloEngine::FoliageLod::Sanitise(authored);
                            const f32 effective =
                                sane.SolidFade
                                    ? OloEngine::FoliageLod::SolidEffectiveKeepFraction(sane.MinFraction, sane.FadeFraction)
                                    : OloEngine::FoliageLod::EffectiveKeepFraction(sane.MinFraction, sane.FadeFraction);
                            const f32 needed = 1.0f / std::sqrt(effective);
                            const f32 achieved = std::clamp(needed, 1.0f, std::max(sane.MaxScale, 1.0f));
                            if (achieved + 1e-4f < needed)
                            {
                                ImGui::TextColored(
                                    ImVec4(1.0f, 0.75f, 0.2f, 1.0f),
                                    "Coverage falls to %.0f%% at the floor (needs %.2fx, capped at %.2fx)",
                                    100.0f * effective * achieved * achieved, needed, achieved);
                            }
                            else
                            {
                                ImGui::TextDisabled("Coverage preserved to the floor (%.2fx at %.0f m)",
                                                    achieved, sane.End);
                            }
                        }
                        if (ImGui::DragFloat("Min Screen Height", &layer.MinScreenHeight, 0.1f, 0.0f, 256.0f, "%.1f px"))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip("A plant smaller than this on the screen is not drawn: the canopy layer "
                                              "of a forest stands for it. 0 draws every plant up to View Distance.");

                        ImGui::Separator();
                        ImGui::Text("Wind");

                        ImGui::DragFloat("Wind Strength", &layer.WindStrength, 0.01f, 0.0f, 5.0f);
                        ImGui::DragFloat("Wind Speed", &layer.WindSpeed, 0.1f, 0.0f, 20.0f);
                        ImGui::DragFloat("Wind Stiffness", &layer.WindStiffness, 0.01f, 0.0f, 1.0f);
                        ImGui::DragFloat("Branch Weight", &layer.WindBranchWeight, 0.01f, 0.0f, 1.0f);
                        ImGui::DragFloat("Leaf Flutter Weight", &layer.WindLeafWeight, 0.01f, 0.0f, 1.0f);
                        ImGui::Checkbox("Wind Displacement", &layer.WindDebugDisplacement);

                        ImGui::Separator();
                        ImGui::Text("Interaction");
                        ImGui::DragFloat("Interaction Response", &layer.InteractionResponse, 0.01f, 0.0f, 8.0f);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("How strongly this species bends under an actor carrying a\n"
                                              "Foliage Interaction component. 0 = this layer ignores actors.\n"
                                              "Nothing in the scene emits influences until some entity has that\n"
                                              "component, so this slider does nothing on its own.");

                        ImGui::Separator();
                        ImGui::Text("Material");

                        ImGui::ColorEdit3("Base Color", glm::value_ptr(layer.BaseColor));
                        // The rebuild is REQUIRED, not a nicety: Roughness only
                        // reaches the renderer through FoliageRenderer's
                        // generate step, so without this the value the shaders
                        // read stays stale until some other control happens to
                        // trigger one. It was cosmetic before #1234 made this
                        // field consequential; it is not now.
                        if (ImGui::DragFloat("Roughness", &layer.Roughness, 0.01f, 0.02f, 1.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "The layer's surface roughness. Read by the forward, forward+ and "
                            "deferred paths alike since issue #1234 — before that the deferred "
                            "G-Buffer hard-coded 0.9 and this value was authored but unread. A "
                            "Roughness Map below MULTIPLIES it, so a white map is a no-op.");
                        // Dirties the layer for the same reason Roughness does:
                        // the cutoff reaches the shaders (and the impostor
                        // bake) only through the generate step, so without the
                        // rebuild this slider moved a number nothing read.
                        // On RELEASE rather than per tick: a cutoff change
                        // re-bakes the layer's impostor, and the coverage
                        // read-out below follows the drag live from cached
                        // histograms anyway.
                        ImGui::DragFloat("Alpha Cutoff", &layer.AlphaCutoff, 0.01f, 0.0f, 1.0f);
                        if (ImGui::IsItemDeactivatedAfterEdit())
                            component.m_NeedsRebuild = true;

                        // What the cutoff does to each texture the layer draws
                        // (issue #1399), evaluated here every frame from the
                        // renderer's cached histograms — so it follows the
                        // slider while it is dragged, without waiting for the
                        // rebuild. The same verdict the log warns with.
                        if (component.m_Renderer)
                        {
                            for (const auto& entry : component.m_Renderer->GetAlphaCoverage(static_cast<u32>(i)))
                            {
                                namespace AC = OloEngine::FoliageAlphaCoverage;
                                const std::string file =
                                    std::filesystem::path(entry.Texture.ToStdString()).filename().string();
                                if (!entry.Measured)
                                {
                                    ImGui::TextDisabled("  %s  %s: not measured", AC::RoleName(entry.Kind), file.c_str());
                                    ImGui::SetItemTooltip("The texture could not be decoded on the CPU (a cooked "
                                                          "container?). OloEngine.log says why.");
                                    continue;
                                }
                                const f32 fraction = entry.Coverage.PassFraction(layer.AlphaCutoff);
                                const AC::Band band = AC::PlausibleBand(entry.Kind);
                                if (AC::Judge(entry.Kind, fraction) == AC::Verdict::Plausible)
                                {
                                    ImGui::TextDisabled("  %s  %s: %.1f%% passes", AC::RoleName(entry.Kind), file.c_str(),
                                                        100.0f * fraction);
                                }
                                else
                                {
                                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f),
                                                       "  %s  %s: %.1f%% passes (expected %.0f-%.0f%%)",
                                                       AC::RoleName(entry.Kind), file.c_str(), 100.0f * fraction,
                                                       100.0f * band.Min, 100.0f * band.Max);
                                }
                                ImGui::SetItemTooltip(
                                    "Share of %s that survives the alpha test at this cutoff, measured over the "
                                    "surface that samples '%s' rather than the whole image. A diagnostic only: "
                                    "nothing is clamped or refused.",
                                    entry.Surface.GetData(), entry.Texture.GetData());
                            }
                        }

                        // ── Leaf material (issue #1234) ──────────────────────
                        ImGui::SeparatorText("Leaf Material");
                        ImGui::TextWrapped(
                            "Two-sided leaf transmission and mapped surface shading. Transmission "
                            "Strength 0 turns the whole thing off, which is what a layer authored "
                            "before this material existed loads as.");

                        const auto pathField = [&](const char* label, FString& path, const char* tip)
                        {
                            char buf[256];
                            std::strncpy(buf, path.GetData(), sizeof(buf) - 1);
                            buf[sizeof(buf) - 1] = '\0';
                            if (ImGui::InputText(label, buf, sizeof(buf)))
                            {
                                path = buf;
                                component.m_NeedsRebuild = true;
                            }
                            ImGui::SetItemTooltip("%s", tip);
                        };

                        pathField("Normal Map", layer.NormalMapPath,
                                  "Tangent-space leaf normals — veins, curl, the shape the albedo "
                                  "cutout cannot carry. LINEAR data, not sRGB. The tangent frame is "
                                  "derived from screen-space derivatives (the foliage vertex stream "
                                  "carries no tangent), so the card, the authored mesh and the "
                                  "impostor all build it the same way.");
                        if (!layer.NormalMapPath.IsEmpty())
                        {
                            if (ImGui::DragFloat("Normal Strength", &layer.NormalStrength, 0.01f, 0.0f, 4.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("0 is exactly the geometric normal; 1 is exactly the map.");
                        }

                        pathField("Roughness Map", layer.RoughnessMapPath,
                                  "Greyscale, read from the RED channel, MULTIPLYING the Roughness "
                                  "above. LINEAR data. A layer with no map shades at the constant.");

                        if (ImGui::DragFloat("Transmission Strength", &layer.TransmissionStrength, 0.01f, 0.0f, 8.0f))
                            component.m_NeedsRebuild = true;
                        ImGui::SetItemTooltip(
                            "How much light the leaf lets through. 0 is OFF: the layer then shades "
                            "as MaterialKind::Generic with no transmission lobe and no thickness "
                            "lane in the G-Buffer, exactly as it did before issue #1234.");

                        if (layer.TransmissionStrength > 0.0f)
                        {
                            if (ImGui::ColorEdit3("Transmission Color", glm::value_ptr(layer.TransmissionColor)))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("The colour light takes on its way through the lamina.");

                            pathField("Thickness Map", layer.ThicknessMapPath,
                                      "Greyscale, read from the RED channel, MULTIPLYING Thickness "
                                      "below. LINEAR data. This is the map that makes thin tips glow "
                                      "and thick midribs stay dark — the variation is the point.");
                            if (ImGui::DragFloat("Thickness", &layer.Thickness, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "Optical thickness of the lamina. With no Thickness Map the whole "
                                "leaf transmits at this value — which is also what the distant "
                                "impostor card uses, because an impostor atlas has no thickness "
                                "channel to vary.");

                            if (ImGui::DragFloat("Lobe Distortion", &layer.TransmissionDistortion, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "How far the exit direction bends back towards the surface normal. "
                                "0 transmits only where the eye is exactly in line with the light "
                                "(a hard glint); higher spreads the glow over the whole leaf.");
                            if (ImGui::DragFloat("Lobe Power", &layer.TransmissionPower, 0.1f, 1.0f, 64.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip("Falloff exponent of the forward-scattering lobe.");
                            if (ImGui::DragFloat("Lobe Wrap", &layer.TransmissionWrap, 0.01f, 0.0f, 1.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "Lambertian back-face mix. Without it a leaf lit at ninety degrees "
                                "to the view transmits nothing and grows a hard terminator down its "
                                "middle.");
                            if (ImGui::DragFloat("Environment Transmission", &layer.TransmissionAmbient, 0.01f, 0.0f, 4.0f))
                                component.m_NeedsRebuild = true;
                            ImGui::SetItemTooltip(
                                "How much of the irradiance arriving on the FAR face is transmitted. "
                                "This is the indirect half of the term and it is sampled from the "
                                "environment along -N, so it moves with the sky — it is not an "
                                "ambient constant. The direct half is shadowed.");
                        }

                        ImGui::TreePop();
                    }

                    ImGui::PopID();
                }

                if (removeIdx >= 0)
                {
                    component.m_Layers.RemoveAt(removeIdx, 1, EAllowShrinking::No);
                    component.m_NeedsRebuild = true;
                }

                ImGui::Separator();
                if (ImGui::Button("Rebuild Foliage"))
                {
                    component.m_NeedsRebuild = true;
                }

                // Runtime info
                if (component.m_Renderer)
                {
                    ImGui::Text("Total Instances: %u", component.m_Renderer->GetTotalInstanceCount());
                    ImGui::Text("Visible Instances: %u", component.m_Renderer->GetVisibleInstanceCount());
                } });

        DrawComponent<WaterComponent>("Water", entity, [](auto& component)
                                      {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::SeparatorText("Geometry");
                if (ImGui::DragFloat("World Size X", &component.m_WorldSizeX, 1.0f, 0.1f, 100000.0f))
                    component.m_NeedsRebuild = true;
                if (ImGui::DragFloat("World Size Z", &component.m_WorldSizeZ, 1.0f, 0.1f, 100000.0f))
                    component.m_NeedsRebuild = true;

                if (i32 resX = static_cast<i32>(component.m_GridResolutionX); ImGui::DragInt("Grid Resolution X", &resX, 1, 2, 512))
                {
                    component.m_GridResolutionX = static_cast<u32>(resX);
                    component.m_NeedsRebuild = true;
                }
                if (i32 resZ = static_cast<i32>(component.m_GridResolutionZ); ImGui::DragInt("Grid Resolution Z", &resZ, 1, 2, 512))
                {
                    component.m_GridResolutionZ = static_cast<u32>(resZ);
                    component.m_NeedsRebuild = true;
                }

                ImGui::SeparatorText("Waves");
                ImGui::DragFloat("Amplitude", &component.m_WaveAmplitude, 0.01f, 0.0f, 100.0f);
                ImGui::DragFloat("Frequency", &component.m_WaveFrequency, 0.01f, 0.0f, 100.0f);
                ImGui::DragFloat("Speed", &component.m_WaveSpeed, 0.01f, 0.0f, 100.0f);
                if (ImGui::DragFloat2("Direction 0", glm::value_ptr(component.m_WaveDir0), 0.01f, -1.0f, 1.0f))
                {
                    if (f32 len = glm::length(component.m_WaveDir0); len > 1e-6f)
                        component.m_WaveDir0 = glm::normalize(component.m_WaveDir0);
                    else
                        component.m_WaveDir0 = { 1.0f, 0.0f };
                }
                ImGui::DragFloat("Steepness 0", &component.m_WaveSteepness0, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Wavelength 0", &component.m_Wavelength0, 0.1f, 0.1f, 500.0f);
                if (ImGui::DragFloat2("Direction 1", glm::value_ptr(component.m_WaveDir1), 0.01f, -1.0f, 1.0f))
                {
                    if (f32 len = glm::length(component.m_WaveDir1); len > 1e-6f)
                        component.m_WaveDir1 = glm::normalize(component.m_WaveDir1);
                    else
                        component.m_WaveDir1 = { 0.7071f, 0.7071f };
                }
                ImGui::DragFloat("Steepness 1", &component.m_WaveSteepness1, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Wavelength 1", &component.m_Wavelength1, 0.1f, 0.1f, 500.0f);

                ImGui::SeparatorText("FFT Ocean (Tessendorf)");
                ImGui::Checkbox("Use FFT Ocean", &component.m_UseFFT);
                if (component.m_UseFFT)
                {
                    // Resolution snapped to a power of two (FFT requirement).
                    static const i32 kFFTResOptions[] = { 32, 64, 128, 256, 512 };
                    i32 resIdx = 2; // default 128
                    for (i32 i = 0; i < 5; ++i)
                        if (static_cast<u32>(kFFTResOptions[i]) == component.m_FFTResolution)
                            resIdx = i;
                    const char* kFFTResLabels[] = { "32", "64", "128", "256", "512" };
                    if (ImGui::Combo("FFT Resolution", &resIdx, kFFTResLabels, 5))
                        component.m_FFTResolution = static_cast<u32>(kFFTResOptions[resIdx]);

                    ImGui::DragFloat("Patch Size (m)", &component.m_FFTPatchSize, 1.0f, 1.0f, 5000.0f);
                    ImGui::DragFloat("Wind Speed (m/s)", &component.m_FFTWindSpeed, 0.1f, 0.1f, 100.0f);
                    if (ImGui::DragFloat2("Wind Direction", glm::value_ptr(component.m_FFTWindDirection), 0.01f, -1.0f, 1.0f))
                    {
                        if (f32 len = glm::length(component.m_FFTWindDirection); len > 1e-6f)
                            component.m_FFTWindDirection = glm::normalize(component.m_FFTWindDirection);
                        else
                            component.m_FFTWindDirection = { 1.0f, 0.0f };
                    }
                    ImGui::DragFloat("FFT Amplitude", &component.m_FFTAmplitude, 0.05f, 0.0f, 100.0f);
                    ImGui::DragFloat("Choppiness", &component.m_FFTChoppiness, 0.01f, 0.0f, 5.0f);
                    ImGui::DragFloat("Height Scale", &component.m_FFTHeightScale, 0.01f, 0.0f, 20.0f);
                    if (i32 seed = static_cast<i32>(component.m_FFTSeed); ImGui::DragInt("Seed", &seed, 1, 0, 1000000))
                        component.m_FFTSeed = static_cast<u32>(std::max(seed, 0));
                    // Band-limited cascade preset (§1.3, issue #969). Two
                    // choices, not a slider: the issue's non-goal is a knob
                    // surface before the fixed preset is visually proven, and
                    // everything the preset decides is derived from the patch
                    // size above.
                    static constexpr std::array<const char*, 2> kCascadeLabels = { "Single tile",
                                                                                  "Three-band preset" };
                    if (i32 cascadeIdx = (component.m_FFTCascades > Ocean::kSingleCascadeCount) ? 1 : 0;
                        ImGui::Combo("Cascades", &cascadeIdx, kCascadeLabels.data(),
                                     static_cast<i32>(kCascadeLabels.size())))
                        component.m_FFTCascades = (cascadeIdx == 1) ? Ocean::kThreeBandCascadeCount
                                                                    : Ocean::kSingleCascadeCount;
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(
                            "Single: one tile at Patch Size carrying the whole spectrum.\n"
                            "Three-band: Patch Size becomes the MID tile, with a broad tile for\n"
                            "long swell and a fine tile for close chop either side of it, at\n"
                            "non-commensurate sizes and one rotated, so the sea does not repeat.");

                    ImGui::Checkbox("GPU Compute FFT", &component.m_FFTUseGpuCompute);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Generate the ocean field with compute shaders (butterfly FFT).\nUntick to use the CPU reference path for comparison.");

                    // Spectrum selection (water-ocean.md §1.4).
                    const char* kSpectrumLabels[] = { "Phillips", "JONSWAP" };
                    i32 spectrumIdx = static_cast<i32>(component.m_FFTSpectrumType);
                    if (ImGui::Combo("Spectrum", &spectrumIdx, kSpectrumLabels, 2))
                        component.m_FFTSpectrumType = static_cast<Ocean::SpectrumType>(std::clamp(spectrumIdx, 0, 1));
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Phillips: classic Tessendorf spectrum.\nJONSWAP: sharper fetch-limited peak (Atlantic/Pacific swell).");
                    if (component.m_FFTSpectrumType == Ocean::SpectrumType::JONSWAP)
                    {
                        ImGui::DragFloat("Peak Enhancement (gamma)", &component.m_FFTJonswapGamma, 0.05f, 1.0f, 10.0f);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("JONSWAP peak sharpness. 1 = Pierson-Moskowitz, 3.3 = mean JONSWAP.");
                        ImGui::DragFloat("Fetch (m)", &component.m_FFTJonswapFetch, 1000.0f, 1.0f, 1000000.0f, "%.0f");
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Distance the wind blows over. Shorter fetch raises the peak frequency (choppier, shorter waves).");
                    }
                }

                ImGui::SeparatorText("Appearance");
                ImGui::ColorEdit3("Shallow Color", glm::value_ptr(component.m_WaterColor));
                ImGui::ColorEdit3("Deep Color", glm::value_ptr(component.m_DeepColor));
                ImGui::DragFloat("Transparency", &component.m_Transparency, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Reflectivity", &component.m_Reflectivity, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Fresnel Power", &component.m_FresnelPower, 0.1f, 0.1f, 20.0f);
                ImGui::DragFloat("Specular Intensity", &component.m_SpecularIntensity, 0.01f, 0.0f, 10.0f);

                ImGui::SeparatorText("Normal Maps");
                ImGui::DragFloat("Normal Map Tiling", &component.m_NormalMapTiling, 0.01f, 0.0f, 50.0f);
                if (ImGui::DragFloat2("Scroll Dir 0", glm::value_ptr(component.m_NormalMapScrollDir0), 0.01f, -1.0f, 1.0f))
                {
                    if (auto const len = glm::length(component.m_NormalMapScrollDir0); len > 1e-4f)
                        component.m_NormalMapScrollDir0 /= len;
                    else
                        component.m_NormalMapScrollDir0 = { 1.0f, 0.0f };
                }
                ImGui::DragFloat("Scroll Speed 0", &component.m_NormalMapScrollSpeed0, 0.001f, 0.0f, 1.0f);
                if (ImGui::DragFloat2("Scroll Dir 1", glm::value_ptr(component.m_NormalMapScrollDir1), 0.01f, -1.0f, 1.0f))
                {
                    if (auto const len = glm::length(component.m_NormalMapScrollDir1); len > 1e-4f)
                        component.m_NormalMapScrollDir1 /= len;
                    else
                        component.m_NormalMapScrollDir1 = { 0.0f, 1.0f };
                }
                ImGui::DragFloat("Scroll Speed 1", &component.m_NormalMapScrollSpeed1, 0.001f, 0.0f, 1.0f);
                ImGui::DragFloat("Noise Intensity", &component.m_NoiseIntensity, 0.01f, 0.0f, 1.0f);

                // Normal Map 0 drag-drop
                {
                    ImGui::Text("Normal Map 0: %s", component.m_NormalMap0 != 0 ? "Set" : "None");
                    ImGui::SameLine();
                    ImGui::Button("Drop##NormalMap0", ImVec2(60.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path texPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                if (auto const imported = assetManager->ImportAsset(texPath);
                                    imported != 0 && AssetManager::GetAssetType(imported) == AssetType::Texture2D)
                                    component.m_NormalMap0 = imported;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (component.m_NormalMap0 != 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X##ClearNM0"))
                            component.m_NormalMap0 = 0;
                    }
                }

                // Normal Map 1 drag-drop
                {
                    ImGui::Text("Normal Map 1: %s", component.m_NormalMap1 != 0 ? "Set" : "None");
                    ImGui::SameLine();
                    ImGui::Button("Drop##NormalMap1", ImVec2(60.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path texPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                if (auto const imported = assetManager->ImportAsset(texPath);
                                    imported != 0 && AssetManager::GetAssetType(imported) == AssetType::Texture2D)
                                    component.m_NormalMap1 = imported;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (component.m_NormalMap1 != 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X##ClearNM1"))
                            component.m_NormalMap1 = 0;
                    }
                }

                // Noise Texture drag-drop
                {
                    ImGui::Text("Noise Texture: %s", component.m_NoiseTexture != 0 ? "Set" : "None");
                    ImGui::SameLine();
                    ImGui::Button("Drop##NoiseTex", ImVec2(60.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path texPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                if (auto const imported = assetManager->ImportAsset(texPath);
                                    imported != 0 && AssetManager::GetAssetType(imported) == AssetType::Texture2D)
                                    component.m_NoiseTexture = imported;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (component.m_NoiseTexture != 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X##ClearNoise"))
                            component.m_NoiseTexture = 0;
                    }
                }

                ImGui::SeparatorText("Depth & Refraction");
                ImGui::Checkbox("Refraction Enabled", &component.m_RefractionEnabled);
                ImGui::DragFloat("Depth Softening", &component.m_DepthSofteningDistance, 0.1f, 0.0f, 50.0f);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Distance over which water edges fade (shoreline softening)");
                ImGui::DragFloat("Refraction Distortion", &component.m_RefractionDistortion, 0.001f, 0.0f, 0.5f, "%.3f");
                ImGui::DragFloat("Refraction Height Factor", &component.m_RefractionHeightFactor, 0.01f, 0.0f, 2.0f);
                ImGui::ColorEdit3("Refraction Tint", glm::value_ptr(component.m_RefractionColor));

                ImGui::SeparatorText("Foam");
                // Foam texture drag-drop
                {
                    ImGui::Text("Foam Texture: %s", component.m_FoamTexture != 0 ? "Set" : "None");
                    ImGui::SameLine();
                    ImGui::Button("Drop##FoamTex", ImVec2(60.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path texPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                if (auto const imported = assetManager->ImportAsset(texPath);
                                    imported != 0 && AssetManager::GetAssetType(imported) == AssetType::Texture2D)
                                    component.m_FoamTexture = imported;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (component.m_FoamTexture != 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X##ClearFoam"))
                            component.m_FoamTexture = 0;
                    }
                }
                ImGui::DragFloat("Foam Height Start", &component.m_FoamHeightStart, 0.01f, 0.0f, 2.0f);
                ImGui::DragFloat("Foam Fade Distance", &component.m_FoamFadeDistance, 0.01f, 0.01f, 5.0f);
                ImGui::DragFloat("Foam Tiling", &component.m_FoamTiling, 0.1f, 0.0f, 50.0f);
                ImGui::DragFloat("Foam Brightness", &component.m_FoamBrightness, 0.01f, 0.0f, 5.0f);
                ImGui::DragFloat("Foam Angle Exponent", &component.m_FoamAngleExponent, 0.1f, 0.1f, 10.0f);
                ImGui::DragFloat("Shoreline Foam Power", &component.m_ShorelineFoamPower, 0.1f, 0.1f, 10.0f);
                ImGui::DragFloat("Foam Coverage", &component.m_FoamCoverage, 0.005f, 0.0f, 1.0f);
                ImGui::SetItemTooltip("Fraction of the noise range that lets whitecaps form. "
                                      "0 = none; 0.12 is the calm default; raise it for a built sea.");

                ImGui::SeparatorText("Wake Foam");
                ImGui::Checkbox("Wake Foam Enabled", &component.m_WakeFoamEnabled);
                ImGui::SetItemTooltip("Persistent, world-anchored foam left by boats, propellers and "
                                      "impacts (issue #967). One field per scene: the LARGEST enabled "
                                      "water surface publishes these settings.");
                ImGui::DragFloat("Wake Intensity", &component.m_WakeFoamIntensity, 0.01f, 0.0f, 4.0f);
                ImGui::DragFloat("Wake Half-Life", &component.m_WakeFoamHalfLife, 0.05f, 0.05f, 120.0f, "%.2f s");
                ImGui::SetItemTooltip("Seconds for the trail to fade to half. Exponential, so it is "
                                      "independent of frame rate.");
                ImGui::DragFloat("Wake Fade Start", &component.m_WakeFoamFadeStart, 1.0f, 0.0f, 2000.0f, "%.0f m");
                ImGui::DragFloat("Wake Fade End", &component.m_WakeFoamFadeEnd, 1.0f, 1.0f, 4000.0f, "%.0f m");
                ImGui::SetItemTooltip("Camera distance over which the wake fades out. Deliberately much "
                                      "longer than the crest-foam fade — a wake is low-frequency and "
                                      "does not alias toward the horizon the way whitecaps do.");

                ImGui::SeparatorText("Wake Shape");
                ImGui::Checkbox("Wake Shape Enabled", &component.m_WakeShapeEnabled);
                ImGui::SetItemTooltip("Boats physically shape the water (issue #968): a bow bump, a "
                                      "stern trough, a Kelvin V-ridge from the hull's recent path, and "
                                      "the ocean flattened inside the hull footprint so a crest cannot "
                                      "rise through the deck. Same 'largest surface publishes' rule as "
                                      "Wake Foam above.");
                ImGui::Checkbox("Wake Affects Physics", &component.m_WakeShapeAffectsPhysics);
                ImGui::SetItemTooltip("OFF = visual only: the wake shapes what you see and nothing that "
                                      "floats. ON = buoyancy samples the same surface, so boats and "
                                      "buoys ride each other's wake. Leave off until the scene looks "
                                      "right — a wrong visual wake looks wrong, a wrong physical one "
                                      "launches the boat.");
                ImGui::DragFloat("Wake Height Scale", &component.m_WakeShapeHeightScale, 0.01f, 0.0f, 4.0f);
                ImGui::SetItemTooltip("Multiplier on the wake height. 0 disables the hull flattening "
                                      "too, so it cannot leave a footprint pressed into the sea.");
                ImGui::DragFloat("Hull Flatten", &component.m_WakeShapeFlattenStrength, 0.01f, 0.0f, 1.0f);
                ImGui::SetItemTooltip("How much of the ocean displacement the hull footprint removes. "
                                      "1 = dead flat inside the hull.");

                ImGui::SeparatorText("Shore Waves");
                ImGui::Checkbox("Shore Waves", &component.m_ShoreWavesEnabled);
                ImGui::SetItemTooltip("Shoaling, refraction and breaking against a seabed depth field "
                                      "resampled from the scene's terrain (issue #1033). Waves slow "
                                      "and bunch up in shallow water, turn to arrive parallel to the "
                                      "beach, and break where they can no longer stand up. Costs one "
                                      "bake per seabed change and one texture fetch per surface "
                                      "vertex; a water tile with no terrain under it changes nothing.");
                ImGui::DragFloat("Breaker Index", &component.m_ShoreBreakerIndex, 0.005f, 0.02f, 2.0f);
                ImGui::SetItemTooltip("The wave-amplitude / water-depth limit the surf zone breaks at. "
                                      "0.39 is the physical value. LOWER it to move the breaker line "
                                      "into deeper water and widen the visible band — worth doing on a "
                                      "sea whose amplitude is small for mesh-Nyquist reasons rather "
                                      "than physical ones.");
                ImGui::DragFloat("Breaker Foam", &component.m_ShoreFoamGain, 0.01f, 0.0f, 4.0f);
                ImGui::SetItemTooltip("Multiplier on the breaking-wave foam. 0 keeps the wave SHAPE and "
                                      "drops the white water, which is how to tell whether a shoreline "
                                      "reads because of the geometry or only because of the foam.");
                ImGui::DragFloat("Breaker Fade Start", &component.m_ShoreFoamFadeStart, 1.0f, 0.0f, 5000.0f);
                ImGui::DragFloat("Breaker Fade End", &component.m_ShoreFoamFadeEnd, 1.0f, 1.0f, 5000.0f);
                ImGui::SetItemTooltip("Camera distances over which the breaker foam fades out. Much "
                                      "longer than the crest-foam fade on purpose: surf on a beach is "
                                      "exactly what you are meant to see from a boat well offshore.");

                ImGui::SeparatorText("Foam Advection");
                ImGui::Checkbox("Advect Foam", &component.m_FoamAdvectionEnabled);
                ImGui::SetItemTooltip("Store open-ocean foam in a world-anchored field and let it "
                                      "DRIFT with the surface instead of whitening wherever the "
                                      "wave happens to be folding right now (issue #1034). "
                                      "Whitecaps stop pulsing in place.\n\n"
                                      "Needs FFT waves: the deposit criterion is the FFT's own "
                                      "folding Jacobian, so a Gerstner sea has nothing to deposit "
                                      "from and the feature reports itself off.");
                ImGui::DragFloat("Foam Intensity", &component.m_FoamAdvectionIntensity, 0.01f, 0.0f, 4.0f);
                ImGui::SetItemTooltip("Multiplier on the advected field. 0 keeps the pass running "
                                      "and makes the result invisible — the A/B setting for "
                                      "telling advected foam apart from the crest and shoreline "
                                      "terms it sits alongside.");
                ImGui::DragFloat("Foam Half-Life", &component.m_FoamAdvectionHalfLife, 0.05f, 0.05f, 120.0f, "%.2f s");
                ImGui::SetItemTooltip("Seconds for deposited foam to halve. Shorter than the wake's "
                                      "on purpose: a whitecap is gone in a few seconds, a boat's "
                                      "churn is not.");
                ImGui::DragFloat("Foam Threshold", &component.m_FoamAdvectionThreshold, 0.005f, 0.0f, 0.99f);
                ImGui::SetItemTooltip("Fold signal at which foam starts being laid down. RAISE it for "
                                      "a calm sea that should only foam in the steepest crests; lower "
                                      "it for a storm that should be white all over.");
                ImGui::DragFloat("Foam Drift", &component.m_FoamAdvectionDrift, 0.002f, 0.0f, 0.5f);
                ImGui::SetItemTooltip("Fraction of the FFT wind speed taken as the mean surface "
                                      "current. The only part of the advecting velocity with a "
                                      "non-zero mean, so it is the whole reason a foam patch ends up "
                                      "somewhere else rather than oscillating about where it started. "
                                      "The physical figure is nearer 1.5%%; the default exaggerates "
                                      "it so the drift reads over a handful of frames.");

                ImGui::SeparatorText("Crest Spray");
                ImGui::Checkbox("Crest Spray", &component.m_SprayEnabled);
                ImGui::SetItemTooltip("GPU particles thrown off crests that fold hard enough "
                                      "(issue #1034), with ballistic motion and wind drag.\n\n"
                                      "Shares its crest test with Foam Advection above — the same "
                                      "function on the same signal, so a crest that sprays is a "
                                      "crest that foams. Needs FFT waves for the same reason, and "
                                      "emits nothing at all on a calm sea.");
                ImGui::DragFloat("Spray Threshold", &component.m_SprayThreshold, 0.005f, 0.0f, 0.99f);
                ImGui::SetItemTooltip("Fold signal a crest must exceed to spray. Clamped UP to the "
                                      "foam threshold, never below it: droplets flying off water "
                                      "that never went white read as a foam bug.");
                ImGui::DragFloat("Spray Rate", &component.m_SprayRate, 0.1f, 0.0f, 200.0f, "%.1f /s");
                ImGui::SetItemTooltip("Particles per second from one sample cell at full fold. A "
                                      "PER-CELL rate, so widening the radius adds spray rather than "
                                      "thinning what is already there.");
                ImGui::DragFloat("Spray Radius", &component.m_SprayRadius, 1.0f, 1.0f, 400.0f, "%.0f m");
                ImGui::DragFloat("Spray Launch Speed", &component.m_SprayLaunchSpeed, 0.05f, 0.0f, 30.0f, "%.2f m/s");
                ImGui::DragFloat("Spray Lifetime", &component.m_SprayLifetime, 0.05f, 0.05f, 20.0f, "%.2f s");
                ImGui::DragFloat("Spray Size", &component.m_SprayParticleSize, 0.005f, 0.005f, 2.0f, "%.3f m");

                ImGui::SeparatorText("Rain Ripples");
                ImGui::Checkbox("Rain Ripples", &component.m_RainRipplesEnabled);
                ImGui::SetItemTooltip("Expanding ring impacts stippling the surface while it is "
                                      "raining (issue #1034). Procedural and normal-only — no "
                                      "texture, no extra binding, and the shader returns before its "
                                      "cell walk when nothing is falling, so leaving this on in a "
                                      "scene with no weather costs nothing.\n\n"
                                      "Needs a PrecipitationComponent actually raining: this "
                                      "checkbox is only half the gate. Snow is excluded — a "
                                      "snowflake melts, it does not ring.");
                ImGui::DragFloat("Ripple Strength", &component.m_RainRippleStrength, 0.01f, 0.0f, 4.0f);
                ImGui::SetItemTooltip("Gain on the ripple slope, multiplied by the live precipitation "
                                      "intensity. 0 keeps the feature wired up and invisible, which "
                                      "is how to tell whether a wet-looking sea is the ripples or the "
                                      "rest of the weather.");
                ImGui::DragFloat("Ripple Fade Start", &component.m_RainRippleFadeStart, 1.0f, 0.0f, 2000.0f, "%.0f m");
                ImGui::DragFloat("Ripple Fade End", &component.m_RainRippleFadeEnd, 1.0f, 1.0f, 4000.0f, "%.0f m");
                ImGui::SetItemTooltip("Camera distances over which the ripples fade out. MUCH shorter "
                                      "than any other water fade, and not an art choice: the ripple "
                                      "cell grid is 0.55 m, so the field is undersampled within a few "
                                      "tens of metres and has to be dropped rather than filtered.");

                ImGui::SeparatorText("Subsurface Scattering");
                ImGui::ColorEdit3("SSS Color", glm::value_ptr(component.m_SSSColor));
                ImGui::DragFloat("SSS Intensity", &component.m_SSSIntensity, 0.01f, 0.0f, 5.0f);

                ImGui::SeparatorText("Screen Space Reflections");
                ImGui::Checkbox("SSR Enabled", &component.m_SSREnabled);
                ImGui::DragFloat("SSR Max Steps", &component.m_SSRMaxSteps, 1.0f, 0.0f, 256.0f, "%.0f");
                ImGui::DragFloat("SSR Step Size", &component.m_SSRStepSize, 0.01f, 0.01f, 1.0f);
                ImGui::DragFloat("SSR Max Distance", &component.m_SSRMaxDistance, 1.0f, 1.0f, 200.0f);
                ImGui::DragFloat("SSR Thickness", &component.m_SSRThickness, 0.05f, 0.01f, 5.0f);

                ImGui::SeparatorText("Tessellation");
                ImGui::Checkbox("Tessellation Enabled", &component.m_TessellationEnabled);
                if (component.m_TessellationEnabled)
                {
                    ImGui::DragFloat("Tessellation Factor", &component.m_TessellationFactor, 0.5f, 1.0f, 64.0f, "%.1f");
                    if (ImGui::DragFloat("Tess Min Distance", &component.m_TessMinDistance, 1.0f, 1.0f, 500.0f))
                        component.m_TessMaxDistance = std::max(component.m_TessMaxDistance, component.m_TessMinDistance + 1.0f);
                    if (ImGui::DragFloat("Tess Max Distance", &component.m_TessMaxDistance, 1.0f, 10.0f, 1000.0f))
                        component.m_TessMaxDistance = std::max(component.m_TessMaxDistance, component.m_TessMinDistance + 1.0f);
                }

                ImGui::SeparatorText("Surface Grid");
                ImGui::Checkbox("Projected Grid", &component.m_ProjectedGridEnabled);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Read the surface mesh's UV as a screen coordinate and ray-cast it onto the water "
                                      "plane (issue #1035). Grid Resolution then counts quads across the VIEWPORT, not "
                                      "across the world, so lower it accordingly -- but not all the way: part of the grid "
                                      "is laid out outside the frame so a crest can lift water into the bottom edge. "
                                      "WaterShowcase uses 256x144 for ~60 px per on-screen triangle at 1080p.");

                ImGui::SeparatorText("Underwater");
                ImGui::Checkbox("Render From Below", &component.m_RenderFromBelow);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Draw the water plane double-sided so it stays visible when the camera dips underwater");
                ImGui::ColorEdit3("Underwater Fog Color", glm::value_ptr(component.m_UnderwaterFogColor));
                ImGui::DragFloat("Underwater Fog Density", &component.m_UnderwaterFogDensity, 0.005f, 0.0f, 10.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Per-metre exponential absorption applied to the scene while the camera is below this surface");

                ImGui::SeparatorText("Underwater Refraction");
                ImGui::DragFloat("Refraction Strength", &component.m_UnderwaterRefractionStrength, 0.0005f, 0.0f, 0.1f, "%.4f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Screen-space wobble amplitude (UV units) applied to the underwater image. 0 disables.");
                ImGui::DragFloat("Refraction Scale", &component.m_UnderwaterRefractionScale, 0.5f, 0.0f, 200.0f, "%.1f");
                ImGui::DragFloat("Refraction Speed", &component.m_UnderwaterRefractionSpeed, 0.05f, 0.0f, 50.0f, "%.2f");
                ImGui::DragFloat("Chromatic Strength", &component.m_UnderwaterChromaticStrength, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Per-channel RGB split of the refraction offset (chromatic aberration). 0 disables.");

                ImGui::SeparatorText("Caustics");
                ImGui::DragFloat("Caustics Intensity", &component.m_CausticsIntensity, 0.01f, 0.0f, 10.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Brightness of the animated caustic light projected onto submerged geometry. 0 disables.");
                ImGui::DragFloat("Caustics Scale", &component.m_CausticsScale, 0.005f, 0.001f, 10.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("World-space frequency of the caustic cells (smaller = larger cells)");
                ImGui::DragFloat("Caustics Speed", &component.m_CausticsSpeed, 0.01f, 0.0f, 50.0f, "%.2f");
                ImGui::DragFloat("Caustics Max Depth", &component.m_CausticsMaxDepth, 0.5f, 0.1f, 1000.0f, "%.1f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Metres below the surface where caustics fade to zero");
                ImGui::ColorEdit3("Caustics Color", glm::value_ptr(component.m_CausticsColor));

                ImGui::SeparatorText("God Rays");
                ImGui::DragFloat("God Ray Intensity", &component.m_GodRayIntensity, 0.01f, 0.0f, 10.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Brightness of the volumetric light shafts streaming down through the "
                                      "surface (only visible underwater, with the sun on screen). 0 disables.");
                ImGui::DragFloat("God Ray Decay", &component.m_GodRayDecay, 0.005f, 0.0f, 0.999f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Per-sample falloff along the radial march toward the sun (lower = shorter shafts)");
                ImGui::DragFloat("God Ray Density", &component.m_GodRayDensity, 0.01f, 0.0f, 2.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How far toward the sun (in screen space) the shafts reach");
                ImGui::DragFloat("God Ray Weight", &component.m_GodRayWeight, 0.005f, 0.0f, 2.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Per-sample additive weight (overall shaft strength along the march)");
                int godRaySamples = static_cast<int>(component.m_GodRaySamples);
                if (ImGui::DragInt("God Ray Samples", &godRaySamples, 1.0f, 1, 256))
                    component.m_GodRaySamples = static_cast<u32>(std::clamp(godRaySamples, 1, 256));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Radial-blur step count — higher is smoother but costs more");
                ImGui::ColorEdit3("God Ray Color", glm::value_ptr(component.m_GodRayColor));
                ImGui::DragFloat("God Ray Sun Falloff", &component.m_GodRaySunFalloff, 0.25f, 1.0f, 64.0f, "%.1f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Tightness of the sun source — higher = narrower, more focused shafts");
                ImGui::DragFloat("God Ray Dapple Floor", &component.m_GodRayDappleFloor, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Surface-wave shimmer depth: 0 = shafts fully extinguish in wave troughs, "
                                      "1 = no dappling (smooth shafts)");

                ImGui::Separator();
                if (ImGui::Button("Rebuild Mesh"))
                {
                    component.m_NeedsRebuild = true;
                } });

        DrawComponent<BuoyancyComponent>("Buoyancy", entity, [](auto& component)
                                         {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::SeparatorText("Probes");
                ImGui::DragFloat3("Probe Extents", glm::value_ptr(component.m_ProbeExtents), 0.01f, 0.01f, 1000.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Local half-extents of the buoyancy box; its 8 corners are the submersion probes. Match to the collider for a sensible displaced volume.");
                ImGui::DragFloat("Submergence Ramp", &component.m_SubmergenceRamp, 0.01f, 0.001f, 100.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Metres over which a probe transitions dry -> fully submerged (smooths the waterline).");

                ImGui::SeparatorText("Forces");
                ImGui::DragFloat("Fluid Density", &component.m_FluidDensity, 1.0f, 1.0f, 100000.0f, "%.0f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("kg/m^3. Fresh water ~1000. The body floats when its mass < density * box volume.");
                ImGui::DragFloat("Buoyancy Scale", &component.m_BuoyancyScale, 0.01f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Linear Drag", &component.m_LinearDrag, 0.01f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Angular Drag", &component.m_AngularDrag, 0.01f, 0.0f, 1000.0f, "%.2f");

                ImGui::TextDisabled("Needs a dynamic Rigidbody 3D over a Water surface."); });

        // Boat (issue #438) — the horizontal half of a boat; Buoyancy owns the
        // vertical one, hence the "pair me with Buoyancy" hint at the bottom.
        DrawComponent<BoatComponent>("Boat", entity, [](auto& component)
                                     {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::SeparatorText("Propulsion");
                ImGui::DragFloat("Max Thrust", &component.m_MaxThrust, 50.0f, 0.0f, 1.0e9f, "%.0f N");
                ImGui::DragFloat("Drive Offset Z", &component.m_ThrustOffsetZ, 0.05f, -1000.0f, 1000.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Where the propeller pushes, along the hull's local Z. Negative = astern (a stern drive).");
                ImGui::DragFloat("Drive Offset Y", &component.m_ThrustOffsetY, 0.05f, -1000.0f, 1000.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Drive depth below the hull origin. Also the fallback keel depth when there is no Buoyancy component.");

                ImGui::SeparatorText("Rudder");
                ImGui::DragFloat("Max Rudder Torque", &component.m_MaxRudderTorque, 100.0f, 0.0f, 1.0e9f, "%.0f N.m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Absolute torque, so the turn rate falls off with hull inertia - scale it with the boat.");
                ImGui::DragFloat("Rudder Authority Speed", &component.m_RudderAuthoritySpeed, 0.1f, 0.01f, 1000.0f, "%.2f m/s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Forward speed for full rudder authority. Below it the rudder is proportionally weaker; astern it reverses.");

                ImGui::SeparatorText("Hull");
                ImGui::DragFloat("Lateral Drag", &component.m_LateralDrag, 0.05f, 0.0f, 1000.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Keel resistance to sideways slip - this is what makes the hull TRACK through a turn.");
                ImGui::DragFloat("Forward Drag", &component.m_ForwardDrag, 0.01f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Yaw Drag", &component.m_YawDrag, 0.05f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Immersion Depth", &component.m_ImmersionDepth, 0.01f, 0.001f, 100.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Metres of water over a point before it counts as fully immersed. Smooths thrust/drag across wave crests.");

                ImGui::SeparatorText("Driver Input");
                ImGui::SliderFloat("Throttle", &component.m_ThrottleInput, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Steer", &component.m_SteerInput, -1.0f, 1.0f, "%.2f");

                ImGui::TextDisabled("Needs a dynamic Rigidbody 3D over a Water surface.");
                ImGui::TextDisabled("Pair with Buoyancy - that owns floating; this owns driving."); });

        // Sail (issue #899) — wind propulsion. The air-side sibling of Boat.
        DrawComponent<SailComponent>("Sail", entity, [](auto& component)
                                     {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::SeparatorText("Rig");
                ImGui::DragFloat("Sail Area", &component.m_SailArea, 0.5f, 0.0f, 100000.0f, "%.1f m2");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("The RIG's total effective area, not the drawn sail's. Tune against hull mass and drag.");
                ImGui::DragFloat("Air Density", &component.m_AirDensity, 0.01f, 0.0f, 100.0f, "%.3f kg/m3");
                ImGui::DragFloat("Max Normal Coefficient", &component.m_MaxNormalCoefficient, 0.05f, 0.0f, 100.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Peak force coefficient, sail broadside to the wind. Flat plate ~2.0; a real sail 1.2-1.8.");
                ImGui::DragFloat("Max Yard Angle", &component.m_MaxYardAngleDeg, 0.5f, 0.0f, 90.0f, "%.1f deg");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How far the yard braces from square. THIS is what sets how close to the wind the boat can point.");
                ImGui::DragFloat("Trim Rate", &component.m_TrimRateDeg, 1.0f, 0.0f, 3600.0f, "%.0f deg/s");

                ImGui::SeparatorText("Centre of Effort");
                ImGui::DragFloat("Height", &component.m_CentreOfEffortY, 0.05f, -1000.0f, 1000.0f, "%.2f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Above the hull origin. This is what produces HEEL - it is not a cosmetic offset.");
                ImGui::DragFloat("Offset Z", &component.m_CentreOfEffortZ, 0.05f, -1000.0f, 1000.0f, "%.2f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Along the hull's local Z. A rig AFT of the centre of mass gives weather helm.");

                ImGui::SeparatorText("Driver Input");
                ImGui::Checkbox("Auto Trim", &component.m_AutoTrim);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Solve the yard angle that maximises forward drive. Off = Trim below drives the yard directly.");
                ImGui::BeginDisabled(component.m_AutoTrim);
                ImGui::SliderFloat("Trim", &component.m_TrimInput, -1.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Manual yard angle as a fraction of Max Yard Angle. Positive is the trim for wind from STARBOARD.");
                ImGui::EndDisabled();
                ImGui::SliderFloat("Sail Set", &component.m_SailSetInput, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Reefing. 1 = full sail, 0 = bare poles. Scales the effective area, which is how you depower in a blow.");

                // Live readouts. SailSystem owns these, so they are shown, never
                // edited - an editable copy would just be overwritten next tick.
                ImGui::SeparatorText("Readout (runtime)");
                ImGui::Text("Apparent wind: %.1f m/s at %.0f deg%s", component.m_ApparentWindSpeed,
                            glm::degrees(component.m_ApparentWindAngle),
                            component.m_ApparentWindAngle >= 0.0f ? " (starboard)" : " (port)");
                ImGui::Text("Yard: %.0f deg  |  Drive: %.0f N  |  Heel: %.0f N",
                            glm::degrees(component.m_YardAngle), component.m_DriveForce, component.m_HeelForce);
                if (component.m_Luffing)
                    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Luffing - the sail is not driving.");

                ImGui::TextDisabled("Needs a dynamic Rigidbody 3D and scene Wind enabled.");
                ImGui::TextDisabled("Pair with Boat - that owns the water, this owns the air."); });

        // Discovery loop (issue #881).
        DrawComponent<DiscoverableComponent>("Discoverable", entity, [](auto& component)
                                             {
                ImGui::InputText("Display Name", &component.m_DisplayName);
                ImGui::TextDisabled("Pair with a trigger Rigidbody 3D + Collider on this entity to register a visit."); });

        DrawComponent<DiscoveredSetComponent>("Discovered Set", entity, [](auto& component)
                                              {
                ImGui::Text("Discovered: %d", static_cast<int>(component.m_Discovered.Num()));
                ImGui::TextDisabled("Populated at runtime by the discovery system; not hand-authored."); });

        // Destructible (issue #459) — shatters into pre-authored debris chunks on
        // damage. The chunk mesh is optional: without one the object's own mesh is
        // reused scaled down, and without that a cube primitive (ADR 0013).
        DrawComponent<DestructibleComponent>("Destructible", entity, [](auto& component)
                                             {
                ImGui::SeparatorText("Integrity");
                ImGui::DragFloat("Health", &component.m_Health, 1.0f, 0.0f, 1.0e9f, "%.1f");
                ImGui::DragFloat("Max Health", &component.m_MaxHealth, 1.0f, 0.0f, 1.0e9f, "%.1f");
                ImGui::DragFloat("Damage Threshold", &component.m_DamageThreshold, 0.5f, 0.0f, 1.0e9f, "%.1f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Chip resistance: hits weaker than this are ignored entirely. 0 = every hit lands.");

                ImGui::SeparatorText("Debris");

                // Pre-fractured chunk mesh (ADR 0013). Same generic
                // CONTENT_BROWSER_ITEM + type-filter idiom as the Weather Map /
                // Tileset slots. Empty is a valid, documented choice: the break
                // path then reuses the object's own mesh scaled down, and failing
                // that a cube primitive.
                std::string chunkMeshLabel = component.m_ChunkMesh != 0
                    ? "Chunk Mesh: " + std::to_string(static_cast<u64>(component.m_ChunkMesh))
                    : "Chunk Mesh: None (reuse this object's mesh)";
                ImGui::Button(chunkMeshLabel.c_str(), ImVec2(-1.0f, 0.0f));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Drag a MeshSource asset here to spawn pre-fractured debris.\n"
                                      "None = reuse this object's own mesh scaled down, else a cube.");
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                    {
                        std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                        if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                        {
                            AssetHandle handle = assetManager->ImportAsset(assetPath);
                            if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::MeshSource)
                            {
                                component.m_ChunkMesh = handle;
                            }
                            else if (handle != 0)
                            {
                                OLO_WARN("Dropped asset is not a MeshSource (type: {0})",
                                         AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (component.m_ChunkMesh != 0)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear##ChunkMesh"))
                        component.m_ChunkMesh = 0;
                }

                int chunkCount = static_cast<int>(component.m_ChunkCount);
                if (ImGui::DragInt("Chunk Count", &chunkCount, 1.0f, 0, 64))
                    component.m_ChunkCount = static_cast<u32>(std::clamp(chunkCount, 0, 64));
                ImGui::DragFloat("Chunk Scale", &component.m_ChunkScale, 0.01f, 0.01f, 10.0f, "%.3f");
                ImGui::DragFloat("Chunk Mass", &component.m_ChunkMass, 0.05f, 0.001f, 1.0e6f, "%.3f kg");
                ImGui::DragFloat("Explosion Impulse", &component.m_ExplosionImpulse, 0.1f, 0.0f, 1.0e6f, "%.2f");
                ImGui::DragFloat("Debris Lifetime", &component.m_DebrisLifetime, 0.1f, 0.0f, 600.0f, "%.2f s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("0 uses the engine default. Live debris is capped globally; a burst past the cap evicts the oldest pieces.");

                ImGui::SeparatorText("Triggers");
                ImGui::Checkbox("Break On Joint Break", &component.m_BreakOnJointBreak);
                ImGui::Checkbox("Destroy On Break", &component.m_DestroyOnBreak);

                ImGui::BeginDisabled();
                bool broken = component.m_Broken;
                ImGui::Checkbox("Broken (runtime)", &broken);
                ImGui::EndDisabled(); });

        // Structural node (issue #786) — membership in a support graph. Adjacency
        // is DERIVED from collider bounds at runtime, so there is nothing to author
        // here but the anchor flag and the timing of the collapse.
        DrawComponent<StructuralNodeComponent>("Structural Node", entity, [](auto& component)
                                               {
                ImGui::Checkbox("Anchor", &component.m_Anchor);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Ground piece: the support flood starts here and this piece never collapses.\nA structure with no anchor comes down entirely on the first break (and says so in the log).");

                ImGui::DragFloat("Contact Margin", &component.m_ContactMargin, 0.005f, 0.0f, 10.0f, "%.3f m");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Slack added to this piece's bounds when deciding what it touches. Authored blocks rarely sit exactly flush.");

                int maxSpan = static_cast<int>(component.m_MaxLateralSpan);
                if (ImGui::DragInt("Max Lateral Span", &maxSpan, 0.1f, 0, 64))
                    component.m_MaxLateralSpan = static_cast<u32>(std::clamp(maxSpan, 0, 64));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How many sideways steps along a bonded course load may travel before it needs something underneath again.\n0 = no cantilever: a piece must sit on something. Without a limit a wall never partially collapses.");

                ImGui::SeparatorText("Collapse");
                ImGui::DragFloat("Collapse Delay", &component.m_CollapseDelay, 0.01f, 0.0f, 60.0f, "%.3f s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Per hop of distance from the break. 0 drops the whole unsupported set on one tick.");
                ImGui::DragFloat("Fall Duration", &component.m_FallDuration, 0.05f, 0.0f, 60.0f, "%.2f s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How long a detached piece falls as one rigidbody before it shatters. Needs a Rigidbody 3D; without one the piece shatters as soon as it detaches.");
                ImGui::Checkbox("Shatter On Collapse", &component.m_ShatterOnCollapse);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Needs a Destructible on this entity. Off = the piece just keeps falling as one body.");

                ImGui::SeparatorText("Runtime");
                const char* stateNames[] = { "Stable", "Detaching", "Falling", "Collapsed" };
                const u8 stateIndex = static_cast<u8>(component.m_State);
                ImGui::Text("State: %s", stateIndex < IM_ARRAYSIZE(stateNames) ? stateNames[stateIndex] : "?");
                ImGui::Text("Timer: %.3f s", static_cast<double>(component.m_StateTimer));
                ImGui::Text("Hops from break: %u", component.m_CollapseHops); });

        // Aircraft (issue #438) — a force-based fixed-wing flight model.
        DrawComponent<AircraftComponent>("Aircraft", entity, [](auto& component)
                                         {
                ImGui::Checkbox("Enabled", &component.m_Enabled);

                ImGui::SeparatorText("Propulsion");
                ImGui::DragFloat("Max Thrust", &component.m_MaxThrust, 50.0f, 0.0f, 1.0e9f, "%.0f N");

                ImGui::SeparatorText("Wing");
                ImGui::DragFloat("Wing Area", &component.m_WingArea, 0.1f, 0.01f, 10000.0f, "%.2f m2");
                ImGui::DragFloat("Air Density", &component.m_AirDensity, 0.01f, 0.0f, 100.0f, "%.3f kg/m3");
                ImGui::DragFloat("Lift Slope", &component.m_LiftSlope, 0.05f, 0.0f, 100.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("dCl/dAlpha per RADIAN. Thin-airfoil theory gives 2*pi (~6.28); real finite wings sit below it.");
                ImGui::DragFloat("Zero-Lift Cl", &component.m_ZeroLiftCoefficient, 0.01f, -10.0f, 10.0f, "%.3f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Lift coefficient at zero angle of attack (camber). Sets the hands-off trim speed: v = sqrt(2*m*g / (rho*A*Cl0)).");
                ImGui::DragFloat("Stall Angle", &component.m_StallAngleDeg, 0.5f, 0.1f, 90.0f, "%.1f deg");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Past this, lift falls off linearly to zero over the same angle again.");

                ImGui::SeparatorText("Drag");
                ImGui::DragFloat("Parasitic Cd0", &component.m_DragCoefficient, 0.001f, 0.0f, 100.0f, "%.4f");
                ImGui::DragFloat("Induced Drag k", &component.m_InducedDragFactor, 0.001f, 0.0f, 100.0f, "%.4f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Cd = Cd0 + k * Cl^2 - the price of lift, and why a hard turn bleeds speed.");

                ImGui::SeparatorText("Control Surfaces");
                ImGui::DragFloat("Pitch Torque", &component.m_PitchTorque, 100.0f, 0.0f, 1.0e9f, "%.0f N.m");
                ImGui::DragFloat("Roll Torque", &component.m_RollTorque, 100.0f, 0.0f, 1.0e9f, "%.0f N.m");
                ImGui::DragFloat("Yaw Torque", &component.m_YawTorque, 100.0f, 0.0f, 1.0e9f, "%.0f N.m");
                ImGui::DragFloat("Control Authority Speed", &component.m_ControlAuthoritySpeed, 1.0f, 0.01f, 10000.0f, "%.1f m/s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Airspeed for full control authority. Below it the controls go slack, as they do in reality.");

                ImGui::SeparatorText("Stability");
                ImGui::DragFloat("Pitch Damping", &component.m_PitchDamping, 0.1f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Roll Damping", &component.m_RollDamping, 0.1f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Yaw Damping", &component.m_YawDamping, 0.1f, 0.0f, 1000.0f, "%.2f");
                ImGui::DragFloat("Weathervane", &component.m_WeathervaneStrength, 0.05f, 0.0f, 1000.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Static stability: the tail pulling the nose onto the relative wind. Damping alone only SLOWS a divergence - this is what returns the aircraft to trim. 0 = must be flown continuously.");

                ImGui::SeparatorText("Landing Gear");
                ImGui::Checkbox("Has Landing Gear", &component.m_HasLandingGear);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off = an air-only airframe (the fuselage collider is what touches the ground, and it cannot rotate for takeoff). On = three sprung ray-cast legs the aircraft pivots about.");
                if (component.m_HasLandingGear)
                {
                    ImGui::DragFloat("Main Gear Z", &component.m_MainGearOffsetZ, 0.05f, -1000.0f, 1000.0f, "%.2f");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Local Z of the main gear - keep it just BEHIND the centre of mass (a small negative). This is the pivot the elevator rotates the aircraft about, so the shorter the arm the easier it rotates.");
                    ImGui::DragFloat("Main Gear Half-Track", &component.m_MainGearHalfTrack, 0.05f, 0.01f, 1000.0f, "%.2f");
                    ImGui::DragFloat("Nose Gear Z", &component.m_NoseGearOffsetZ, 0.05f, -1000.0f, 1000.0f, "%.2f");
                    ImGui::DragFloat("Gear Length", &component.m_GearLength, 0.05f, 0.01f, 100.0f, "%.2f");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("How far below the origin the wheels reach. Must exceed the fuselage collider's half-height or the belly grounds out and the gear never takes the load.");
                    ImGui::DragFloat("Gear Stiffness", &component.m_GearStiffness, 0.2f, 0.0f, 1000.0f, "%.2f");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Spring rate as a multiple of the aircraft's own weight per metre of compression - airframe-independent, so it does not need re-tuning per mass.");
                    ImGui::SliderFloat("Gear Damping", &component.m_GearDamping, 0.0f, 1.0f, "%.2f");
                    ImGui::DragFloat("Rolling Resistance", &component.m_GearRollingResistance, 0.01f, 0.0f, 1000.0f, "%.3f");
                    ImGui::DragFloat("Lateral Grip", &component.m_GearLateralGrip, 0.1f, 0.0f, 1000.0f, "%.2f");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Tyre sideways grip - what keeps the aircraft tracking down the runway centreline instead of sliding off it.");
                }

                ImGui::SeparatorText("Pilot Input");
                ImGui::SliderFloat("Throttle", &component.m_ThrottleInput, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Pitch", &component.m_PitchInput, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Roll", &component.m_RollInput, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Yaw", &component.m_YawInput, -1.0f, 1.0f, "%.2f");

                ImGui::TextDisabled("Needs a dynamic Rigidbody 3D. Local +Z is the nose, +Y up."); });

        DrawComponent<SnowDeformerComponent>("Snow Deformer", entity, [](auto& component)
                                             {
                ImGui::DragFloat("Deform Radius", &component.m_DeformRadius, 0.01f, 0.01f, 10.0f, "%.2f");
                ImGui::DragFloat("Deform Depth", &component.m_DeformDepth, 0.01f, 0.0f, 2.0f, "%.3f");
                ImGui::DragFloat("Falloff Exponent", &component.m_FalloffExponent, 0.1f, 0.1f, 10.0f, "%.1f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("1 = linear, 2 = quadratic, higher = sharper edge");
                ImGui::DragFloat("Compaction Factor", &component.m_CompactionFactor, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("0 = full removal, 1 = compact only");
                ImGui::Checkbox("Emit Ejecta", &component.m_EmitEjecta); });

        DrawComponent<FoliageInteractionComponent>("Foliage Interaction", entity, [](auto& component)
                                                   {
                // This component is the feature's switch: while no entity in the
                // scene carries one, the foliage shaders contribute exactly
                // zero. Say so, because an author who has only turned up a
                // layer's Interaction Response and seen nothing happen has no
                // other way to find out (issue #1238).
                ImGui::Checkbox("Enabled", &component.m_Enabled);
                ImGui::DragFloat("Radius", &component.m_Radius, 0.01f, 0.05f, 64.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Horizontal reach. Foliage outside it is untouched.");
                ImGui::DragFloat("Height", &component.m_Height, 0.01f, 0.0f, 64.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("How far ABOVE this entity a plant's root may sit and still bend.\n"
                                      "The influence is a cylinder, so an actor on a ledge does not\n"
                                      "flatten the meadow underneath it.");
                ImGui::DragFloat("Strength", &component.m_Strength, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Peak displacement in world units, before the layer's response.\n"
                                      "A bigger bend is asked for on the LAYER, via Interaction Response.");
                ImGui::DragFloat("Falloff", &component.m_Falloff, 0.1f, 0.25f, 16.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("1 = linear, 2 = quadratic, higher = the bend hugs the centre");
                ImGui::DragFloat("Recovery Seconds", &component.m_RecoverySeconds, 0.01f, 0.02f, 8.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Time constant for standing back up. Frame-rate independent:\n"
                                      "the same seconds at 30 fps and at 144.");
                ImGui::DragFloat("Trail Spacing", &component.m_TrailSpacing, 0.01f, 0.0f, 64.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Distance between planted footprints. 0 = no trail; the bend\n"
                                      "follows this entity and the grass springs up as it passes.\n"
                                      "About one stride is what reads as tracks through grass."); });

        DrawComponent<VirtualMeshComponent>("Virtual Mesh", entity, [this, entity](auto& component)
                                            {
            // Every "this will silently render nothing / render wrong" condition the
            // virtual-geometry path can hit is surfaced here. The engine only
            // OLO_CORE_WARNs about them, which means a VirtualMeshComponent can sit in
            // the scene drawing nothing with no on-screen explanation at all (issue #629).
            auto warnBanner = [](const char* text)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("%s", text);
                ImGui::PopStyleColor();
            };

            // Virtual geometry is deferred-by-design: the compute software
            // rasterizer writes a visibility buffer whose material-resolve pass
            // reconstructs the G-Buffer, and Forward/Forward+ have no G-Buffer to
            // resolve into — so VirtualGeometryPass self-disables outside Deferred
            // (RenderPipelineBuilderScene). Without this notice the component just
            // renders nothing, with nothing on screen to explain why.
            if (auto& rendererSettings = Renderer3D::GetRendererSettings();
                rendererSettings.Path != RenderingPath::Deferred)
            {
                warnBanner("Not rendering: virtual geometry requires the Deferred rendering path.");
                if (ImGui::Button("Switch to Deferred"))
                {
                    // A scene edit since #1601: the path is saved with the scene.
                    ChangeRenderingPath(m_CommandHistory, RenderingPath::Deferred);
                }
                ImGui::Separator();
            }

            // An entity carrying BOTH a MeshComponent and a VirtualMeshComponent is drawn by
            // BOTH scene loops — the same geometry submitted twice, z-fighting against itself
            // and paying for both paths. Nothing rejects it; it just looks subtly wrong.
            if (entity && entity.HasComponent<MeshComponent>())
            {
                warnBanner("This entity also has a Mesh component: the geometry is submitted by BOTH the classic and "
                           "the virtual path, so it draws twice (z-fighting / double cost). Remove one of them.");
                ImGui::Separator();
            }

            // Source-level rejections. The builder refuses a skinned / morph-target source
            // (a static cluster DAG cannot follow runtime deformation) and only OLO_CORE_WARNs
            // about it, so the component renders nothing at all with nothing on screen to say why.
            if (component.m_MeshSource != 0 &&
                AssetManager::GetAssetType(component.m_MeshSource) == AssetType::MeshSource)
            {
                if (Ref<MeshSource> const source = AssetManager::GetAsset<MeshSource>(component.m_MeshSource))
                {
                    if (source->HasSkeleton() || source->HasMorphTargets())
                    {
                        warnBanner("Not rendering: this mesh is skinned or has morph targets. Virtualized geometry "
                                   "bakes a STATIC cluster LOD DAG, so it cannot follow runtime deformation — the "
                                   "builder rejects the source. Use a classic Mesh component for animated meshes.");
                        ImGui::Separator();
                    }

                    // AlphaMode::Blend cannot be expressed in a deferred G-Buffer (one opaque
                    // surface per pixel, no blend state), so the virtual pass SKIPS blended
                    // parts rather than writing them out fully opaque. Mirror that here.
                    bool blendedPart = false;
                    if (entity && entity.HasComponent<MaterialComponent>())
                    {
                        blendedPart = entity.GetComponent<MaterialComponent>().m_Material.GetAlphaMode() == AlphaMode::Blend;
                    }
                    else
                    {
                        for (const Ref<Material>& imported : source->GetImportedMaterials())
                        {
                            if (imported && imported->GetAlphaMode() == AlphaMode::Blend)
                            {
                                blendedPart = true;
                                break;
                            }
                        }
                    }
                    if (blendedPart)
                    {
                        warnBanner("Blended material: parts with AlphaMode::Blend are SKIPPED by the virtual pass — a "
                                   "deferred G-Buffer cannot represent blending. Use AlphaMode::Mask, or draw this "
                                   "mesh with a classic Mesh component so it reaches the transparent pass.");
                        ImGui::Separator();
                    }
                }
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);

            // MeshSource asset display + drag-drop target (same generic
            // CONTENT_BROWSER_ITEM + type-filter idiom as AudioSoundGraph).
            std::string handleLabel = component.m_MeshSource != 0
                ? "Mesh: " + std::to_string(static_cast<u64>(component.m_MeshSource))
                : "Mesh: <none — drag a mesh asset here>";
            ImGui::Button(handleLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::MeshSource)
                        {
                            component.m_MeshSource = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a MeshSource (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::DragFloat("Error Threshold (px)", &component.m_ErrorThresholdPixels, 0.05f, 0.05f, 64.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Screen-space error target for the cluster LOD cut; lower = more detail");
            ImGui::Checkbox("Cast Shadows", &component.m_CastShadows);

            // Baked GI (issue #867). One virtual mesh is one MeshSource and so
            // one unwrap and one atlas region; the uv2 reaches the cluster
            // raster through the vertex arena's packed tail, and BOTH sides of
            // the virtual-geometry master switch sample it, so the toggle stays
            // an honest A/B.
            ImGui::Checkbox("Lightmap Static", &component.m_LightmapStatic);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Bake this mesh's indirect lighting into the scene lightmap. "
                                  "The cluster DAG must carry UV2, which only exists after the "
                                  "bake's unwrap, so a mesh with a pre-cooked virtual blob has to "
                                  "be re-imported before it can receive baked GI.");
            } });

        DrawComponent<GroomSoftIntersectionComponent>("Groom Soft Intersections", entity, [](auto& component)
                                                      {
            ImGui::Checkbox("Enabled", &component.m_Enabled);
            ImGui::Checkbox("Automatic distance", &component.m_Automatic);
            if (!component.m_Automatic)
                ImGui::DragFloat("Fade distance (world units)", &component.m_FadeDistance, 0.0001f, 0.0f, 10.0f, "%.5f");
            ImGui::SliderFloat("Protected root fraction", &component.m_ProtectedRoot, 0.0f, 1.0f); });

        // Waterline-driven wet coats (#1615). The state at the bottom is what
        // the scene advances at runtime; editing it previews a wet coat here.
        DrawComponent<GroomWetnessComponent>("Groom Wetness", entity, [](auto& component)
                                             {
            ImGui::Checkbox("Enabled", &component.m_Enabled);
            ImGui::Checkbox("Find the water", &component.m_AutomaticWaterline);
            if (!component.m_AutomaticWaterline)
                ImGui::DragFloat("Water surface height (world)", &component.m_Waterline, 0.01f);
            ImGui::DragFloat("Wet edge half-width (m)", &component.m_Band, 0.001f, 0.005f, 1.0f, "%.3f");
            ImGui::SliderFloat("Rain soak", &component.m_RainSoak, 0.0f, 1.0f);
            ImGui::DragFloat("Soak rate (1/s)", &component.m_SoakRate, 0.01f, 0.0f, 100.0f);
            ImGui::DragFloat("Dry rate (1/s)", &component.m_DryRate, 0.001f, 0.0f, 100.0f, "%.3f");
            ImGui::SeparatorText("When soaked");
            ImGui::SliderFloat("Darkening (absorption x)", &component.m_Darkening, 1.0f, 8.0f);
            ImGui::SliderFloat("Gloss (roughness x)", &component.m_Gloss, 0.05f, 1.0f);
            ImGui::SliderFloat("Sheen (azimuthal spread x)", &component.m_Sheen, 0.05f, 1.0f);
            ImGui::SliderFloat("Flatten", &component.m_Flatten, 0.0f, 1.0f);
            ImGui::SliderFloat("Shorten", &component.m_Shorten, 0.0f, 0.9f);
            ImGui::SliderFloat("Clump", &component.m_Clump, 0.0f, 1.0f);
            ImGui::SeparatorText("State (advanced at runtime)");
            ImGui::SliderFloat("Soaked", &component.m_Immersion, 0.0f, 1.0f);
            ImGui::DragFloat("Water reached (m above origin)", &component.m_SoakedLine, 0.01f, -1000000.0f, 1000000.0f, "%.2f");
            ImGui::SliderFloat("Rain wetness", &component.m_Rain, 0.0f, 1.0f); });

        // Groom curve preview (issue #1232). The panel's job here is to make
        // the STATIC DEBUG PREVIEW steerable and to report what the groom
        // actually contains — an import that dropped its root UVs or its
        // guides is invisible unless the counts are on screen.
        // The entity is captured since #1251: the preview readout below applies the
        // coat's role visibility mask, which lives on a sibling component.
        DrawComponent<GroomComponent>("Groom", entity, [entity](auto& component)
                                      {
            const std::string groomLabel = component.m_Groom != 0
                ? "Groom: " + std::to_string(static_cast<u64>(component.m_Groom))
                : "Groom: <none - drag a .ologroom here>";
            ImGui::Button(groomLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::Groom)
                        {
                            component.m_Groom = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a Groom (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // What the asset holds, and where it came from. Provenance is an
            // acceptance criterion of #1232 precisely because a cooked groom
            // that cannot name its source is unmaintainable.
            if (component.m_Groom != 0)
            {
                if (Ref<GroomAsset> const groom = AssetManager::GetAsset<GroomAsset>(component.m_Groom))
                {
                    ImGui::SeparatorText("Contents");
                    ImGui::Text("Curves: %u   Points: %u", groom->GetCurveCount(), groom->GetPointCount());
                    ImGui::Text("Groups: %u   Guides: %u", groom->GetGroupCount(), groom->GetGuideCount());
                    ImGui::Text("Basis: %s", std::string(ToString(groom->GetBasis())).c_str());
                    const glm::vec3& boundsMin = groom->GetBoundsMin();
                    const glm::vec3& boundsMax = groom->GetBoundsMax();
                    ImGui::Text("Bounds: (%.3f, %.3f, %.3f) - (%.3f, %.3f, %.3f)",
                                boundsMin.x, boundsMin.y, boundsMin.z, boundsMax.x, boundsMax.y, boundsMax.z);
                    ImGui::Text("CPU memory: %.2f MiB",
                                static_cast<f64>(groom->GetCpuMemoryBytes()) / (1024.0 * 1024.0));

                    const GroomProvenance& provenance = groom->GetProvenance();
                    ImGui::SeparatorText("Provenance");
                    ImGui::TextWrapped("Source: %s", provenance.SourcePath.empty() ? "<unrecorded>"
                                                                                   : provenance.SourcePath.c_str());
                    ImGui::Text("Format: %s   Importer v%u",
                                provenance.SourceFormat.empty() ? "<unrecorded>" : provenance.SourceFormat.c_str(),
                                provenance.ImporterVersion);
                    ImGui::Text("Source hash: 0x%016llX",
                                static_cast<unsigned long long>(provenance.SourceContentHash));

                    if (groom->GetGroupCount() > 0)
                    {
                        ImGui::SeparatorText("Groups");
                        for (u32 group = 0; group < groom->GetGroupCount(); ++group)
                        {
                            const glm::vec3 color = GroomGroupColor(group);
                            // The same colour the viewport uses, so a group in
                            // the list can be found on screen by eye.
                            ImGui::ColorButton(("##groomGroup" + std::to_string(group)).c_str(),
                                               ImVec4(color.r, color.g, color.b, 1.0f),
                                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                                               ImVec2(14.0f, 14.0f));
                            ImGui::SameLine();
                            ImGui::Text("%s  (%u curves)", groom->GetGroupNames()[group].c_str(),
                                        groom->GetGroupRanges()[group].CurveCount);
                        }
                    }
                }
                else
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("The referenced groom asset did not load - see OloEngine.log for the reason "
                                       "the .ologroom was rejected.");
                    ImGui::PopStyleColor();
                }
            }

            ImGui::SeparatorText("Debug preview");
            ImGui::Checkbox("Show Preview", &component.m_ShowPreview);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Static debug visualization only. Hair SHADING is a separate feature (#1246); "
                                  "this draws debug lines so an import can be checked by eye.");
            }
            ImGui::Checkbox("Strands", &component.m_ShowStrands);
            ImGui::SameLine();
            ImGui::Checkbox("Roots", &component.m_ShowRoots);
            ImGui::Checkbox("Direction Ramp", &component.m_ShowDirection);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Draws each strand dark at the ROOT and bright at the TIP. A groom imported "
                                  "tip-first still looks like hair; this is what makes the reversal visible.");
            }
            ImGui::SameLine();
            ImGui::Checkbox("Color By Group", &component.m_ColorByGroup);
            ImGui::Checkbox("Guides Only", &component.m_GuidesOnly);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Draw only the curves marked as guides. A production groom is millions of strands "
                                  "and a few hundred guides, so this is the only way to look at them.");
            }

            int maxStrands = static_cast<int>(component.m_MaxPreviewStrands);
            if (ImGui::DragInt("Max Strands", &maxStrands, 16.0f, 1, 200000))
            {
                component.m_MaxPreviewStrands = static_cast<u32>(std::clamp(maxStrands, 1, 200000));
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Every drawn segment is one debug-line command packet, and one entry of the "
                                  "frame's shared 65536-transform buffer. Above this count the preview SUBSAMPLES "
                                  "with a fixed stride, so the visible subset still spans the whole groom rather "
                                  "than showing only its first strands. A dense groom can be held below this "
                                  "number by the segment budget instead (GroomPreviewSettings::MaxSegments), which "
                                  "is why raising this may change nothing.");
            }

            // What the preview will ACTUALLY draw with the current settings.
            // Without this, a groom held back by the segment budget looks like
            // a broken import: "Max Strands 2000" with 667 strands on screen
            // and nothing saying why. PlanGroomPreview is pure — it decides the
            // stride and draws nothing — so recomputing it here costs nothing
            // and cannot disagree with what the viewport does.
            if (component.m_Groom != 0)
            {
                if (Ref<GroomAsset> const groom = AssetManager::GetAsset<GroomAsset>(component.m_Groom))
                {
                    GroomPreviewSettings settings;
                    settings.ShowStrands = component.m_ShowStrands;
                    settings.ShowRoots = component.m_ShowRoots;
                    settings.ShowDirection = component.m_ShowDirection;
                    settings.ColorByGroup = component.m_ColorByGroup;
                    settings.GuidesOnly = component.m_GuidesOnly;
                    settings.MaxStrands = component.m_MaxPreviewStrands;
                    settings.RootMarkerSize = component.m_RootMarkerSize;
                    // The same mask the viewport applies, so this readout counts
                    // the strands that are actually drawn rather than the ones a
                    // coat with a hidden layer would have drawn.
                    if (entity.HasComponent<GroomCoatComponent>())
                    {
                        if (const auto& coat = entity.GetComponent<GroomCoatComponent>(); coat.m_Enabled)
                        {
                            settings.RoleVisibilityMask =
                                coat.m_RoleVisibilityMask & ((1u << GroomCoatRoleCount) - 1u);
                        }
                    }

                    const GroomPreviewStats plan = PlanGroomPreview(*groom, settings);
                    const u32 willDraw = (plan.Stride > 0)
                                             ? ((plan.StrandsAvailable + plan.Stride - 1u) / plan.Stride)
                                             : 0u;
                    ImGui::Text("Drawing %u of %u strands (every %u%s)", willDraw, plan.StrandsAvailable,
                                plan.Stride, plan.Stride == 1u ? "" : "th");
                    if (plan.SegmentBudgetLimited)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::TextWrapped("Held back by the SEGMENT budget, not by Max Strands: every debug line "
                                           "takes one entry of the frame's shared transform buffer. Raising Max "
                                           "Strands will not draw more; turn off Roots, or preview fewer groups.");
                        ImGui::PopStyleColor();
                    }
                }
            }

            ImGui::DragFloat("Root Marker Size", &component.m_RootMarkerSize, 0.001f, 0.0f, 10.0f, "%.4f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("World units. The preview never goes below a bounds-relative size, so 0 means "
                                  "scale it to the groom.");
            }

            // -- Production strand rendering (issue #1246) -----------------
            //
            // A SEPARATE section from the debug preview above, with its own
            // strand budget. The two draw the same asset and answer different
            // questions, and criterion 4 is that the diagnostic one is not
            // advertised as a finished quality tier -- which is a statement
            // about this panel as much as about the renderer.
            ImGui::SeparatorText("Strand rendering");
            ImGui::Checkbox("Render Strands", &component.m_RenderStrands);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Draw the groom as real ribbon geometry that writes depth, instead of (or as "
                                  "well as) the debug lines above. Neutral-lit on purpose: this feature is about "
                                  "VISIBILITY. Fibre scattering and self-shadowing are #1247 and #1248.");
            }

            {
                // The four modes, in GroomCompositionMode order.
                const char* groomModeNames[] = { "Opaque ribbon", "Stochastic alpha", "Alpha to coverage",
                                                 "Weighted-blended OIT" };
                int mode = static_cast<int>(component.m_CompositionMode);
                if (ImGui::Combo("Composition", &mode, groomModeNames, IM_ARRAYSIZE(groomModeNames)))
                {
                    component.m_CompositionMode =
                        static_cast<u8>(std::clamp(mode, 0, static_cast<int>(GroomCompositionMode::Count) - 1));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("What this groom ASKS for. What it gets depends on the frame and is "
                                      "reported below. Stochastic alpha needs a temporal resolve (TAA or FSR2) "
                                      "to converge; without one it falls back rather than shipping noise.");
                }

                // WHAT IT ACTUALLY GETS, and why. Without this line a user who
                // picks Stochastic on a frame with TAA off sees the hard
                // silhouette of the baseline tier and has nowhere to find out
                // that the request was refused, or by what.
                if (const GroomRenderPass* groomPass = Renderer3D::GetGroomRenderPass())
                {
                    const auto requested =
                        IsValidGroomCompositionMode(static_cast<i32>(component.m_CompositionMode))
                            ? static_cast<GroomCompositionMode>(component.m_CompositionMode)
                            : GroomCompositionMode::OpaqueRibbon;
                    const GroomCompositionDecision decision = groomPass->DecideComposition(requested);
                    if (decision.IsFallback())
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::TextWrapped("Active: %s - %s", std::string(ToString(decision.Effective)).c_str(),
                                           std::string(ToString(decision.Reason)).c_str());
                        ImGui::PopStyleColor();
                    }
                    else
                    {
                        ImGui::Text("Active: %s", std::string(ToString(decision.Effective)).c_str());
                    }

                    // WHAT THE PASS HOLDS for every coat (#1533): the cache is
                    // shared, so this is not this entity's share. Logical bytes
                    // requested, not a driver VRAM reading; the GPU rows sum to
                    // the cache total its budget works against.
                    const GroomRenderStats::MemoryBreakdown& memory = groomPass->GetStats().Memory;
                    constexpr double kMiB = 1024.0 * 1024.0;
                    ImGui::TextWrapped("Strand cache, all coats: %.1f MiB GPU = vertices %.1f + indices %.1f + casters "
                                       "%.1f + deformation %.1f + coat volumes %.1f",
                                       static_cast<double>(memory.GpuBytes()) / kMiB,
                                       static_cast<double>(memory.StrandVertexBytes) / kMiB,
                                       static_cast<double>(memory.StrandIndexBytes) / kMiB,
                                       static_cast<double>(memory.CasterIndexBytes) / kMiB,
                                       static_cast<double>(memory.DeformBufferBytes) / kMiB,
                                       static_cast<double>(memory.CoatVolumeBytes) / kMiB);
                    ImGui::TextWrapped("Retained on the CPU (capacity): %.1f MiB = pose segments %.1f + deformation "
                                       "mirrors %.1f + bake inputs %.1f + root tables %.1f + scratch %.1f",
                                       static_cast<double>(memory.CpuBytes()) / kMiB,
                                       static_cast<double>(memory.CpuPoseSegmentBytes) / kMiB,
                                       static_cast<double>(memory.CpuDeformMirrorBytes) / kMiB,
                                       static_cast<double>(memory.CpuBakeInputBytes) / kMiB,
                                       static_cast<double>(memory.CpuRootTableBytes) / kMiB,
                                       static_cast<double>(memory.CpuScratchBytes) / kMiB);
                }
            }

            ImGui::ColorEdit3("Strand Color", glm::value_ptr(component.m_StrandColor));
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The UNLIT albedo, used when this entity has no Groom Fibre Material: the "
                                  "coat is then a neutral colour modulated by a geometric root-to-tip ramp, "
                                  "which is what #1246 shipped. Add a Groom Fibre Material to light it, and "
                                  "this colour stops being read.");
            }

            ImGui::DragFloat("Width Scale", &component.m_WidthScale, 0.01f, 0.01f, 100.0f, "%.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Multiplies the cooked object-space DIAMETERS. An authoring lever for a groom "
                                  "exported at a different unit scale, not a quality knob: at 1.0 a 70 um hair is "
                                  "70 um, which is what the coverage comparison was run at.");
            }

            {
                int renderStrands = static_cast<int>(component.m_MaxRenderStrands);
                if (ImGui::DragInt("Max Render Strands", &renderStrands, 256.0f, 1, 8000000))
                {
                    component.m_MaxRenderStrands = static_cast<u32>(std::clamp(renderStrands, 1, 8000000));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Bounds the ribbon vertex buffer, not a command stream - 4 vertices and 6 "
                                      "indices per curve segment. Over this count the mesh STRIDES over the whole "
                                      "groom rather than taking its first N strands, which after the cook would "
                                      "be one side of the animal.");
                }

                int renderSegments = static_cast<int>(component.m_MaxRenderSegments);
                if (ImGui::DragInt("Max Render Segments", &renderSegments, 1024.0f, 1, 8000000))
                {
                    component.m_MaxRenderSegments = static_cast<u32>(std::clamp(renderSegments, 1, 8000000));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Limits ribbon geometry memory independently of the strand count. "
                                      "Longer curves need more segments; increase this budget to draw a "
                                      "dense coat at its authored strand count and fibre widths.");
                }

                // What the buffer will actually hold. Same argument as the
                // preview plan above: a budget that silently thins a coat is
                // indistinguishable from a broken asset.
                if (component.m_RenderStrands && component.m_Groom != 0)
                {
                    if (Ref<GroomAsset> const groom = AssetManager::GetAsset<GroomAsset>(component.m_Groom))
                    {
                        GroomStrandBuildSettings build;
                        build.MaxStrands = component.m_MaxRenderStrands;
                        build.MaxSegments = component.m_MaxRenderSegments;
                        build.GuidesOnly = component.m_GuidesOnly;
                        const GroomStrandMeshStats plan = PlanGroomStrandMesh(*groom, build);
                        ImGui::Text("Geometry: %u of %u strands (every %u%s), %u segments, %.2f MiB",
                                    plan.StrandsSelected, plan.StrandsAvailable, plan.Stride,
                                    plan.Stride == 1u ? "" : "th", plan.SegmentCount,
                                    static_cast<f64>(plan.VertexBytes + plan.IndexBytes) / (1024.0 * 1024.0));
                        if (plan.SegmentBudgetLimited)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                            ImGui::TextWrapped("Held back by the SEGMENT budget rather than by Max Render "
                                               "Strands: this groom has long strands, so fewer of them fit.");
                            ImGui::PopStyleColor();
                        }
                    }
                }
            } });

        // ── Groom fibre scattering (issue #1247) ───────────────────
        //
        // The panel's job here is to keep the PHYSICS visible while it is being
        // authored. Every slider below is a quantity with a meaning, not a
        // look-development knob, so the section shows what each one resolves to
        // — the absorption a pigment produces, the lobe shifts a tilt produces —
        // rather than only its raw value. A coat that looks wrong is then a
        // question about a number the author can see.
        DrawComponent<GroomFibreComponent>("Groom Fibre Material", entity, [entity](auto& component)
                                           {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there are no strands to light. Add a "
                                   "Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }
            if (!entity.GetComponent<GroomComponent>().m_RenderStrands)
            {
                // NOT an error, and not silently ignored either: the debug
                // preview is a legitimate way to work, and this material lights
                // the PRODUCTION strands only.
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("The Groom component has Render Strands off, so this material is authored but "
                                   "not drawn. Turn Render Strands on to see it.");
                ImGui::PopStyleColor();
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off renders the neutral root-to-tip ramp the visibility pass shipped (#1246).\n"
                                  "That is the A/B control this feature's evidence is measured against, not a\n"
                                  "performance switch.");
            }

            ImGui::SeparatorText("Pigment");
            {
                constexpr std::array<const char*, 4> kModes{ "Melanin (measured)", "Base colour", "Absorption",
                                                             "Base colour, per strand" };
                int mode = static_cast<int>(component.m_PigmentMode);
                if (ImGui::Combo("Mode", &mode, kModes.data(), static_cast<int>(kModes.size())))
                {
                    component.m_PigmentMode = static_cast<u8>(std::clamp(mode, 0, static_cast<int>(kModes.size()) - 1));
                }
            }

            switch (static_cast<GroomFibrePigmentMode>(component.m_PigmentMode))
            {
                case GroomFibrePigmentMode::Melanin:
                    ImGui::DragFloat("Eumelanin", &component.m_Eumelanin, 0.01f, 0.0f, 8.0f);
                    ImGui::DragFloat("Pheomelanin", &component.m_Pheomelanin, 0.01f, 0.0f, 8.0f);
                    ImGui::TextDisabled("1.3 / 0 dark brown   0.1 / 0.05 blonde   0.35 / 1.4 red");
                    break;
                case GroomFibrePigmentMode::BaseColor:
                    ImGui::ColorEdit3("Base colour", glm::value_ptr(component.m_BaseColor));
                    ImGui::TextDisabled("Inverted to an absorption that reproduces this colour once");
                    ImGui::TextDisabled("multiple scattering has had its say, so it moves with roughness.");
                    break;
                case GroomFibrePigmentMode::BaseColorPerStrand:
                    ImGui::ColorEdit3("Base colour", glm::value_ptr(component.m_BaseColor));
                    ImGui::TextDisabled("Each strand absorbs as this colour times its own coat tint: a coat");
                    ImGui::TextDisabled("map's black, rust and white each get their own pigment.");
                    break;
                case GroomFibrePigmentMode::Absorption:
                case GroomFibrePigmentMode::Count:
                    ImGui::DragFloat3("Absorption", glm::value_ptr(component.m_Absorption), 0.01f, 0.0f, 32.0f);
                    ImGui::TextDisabled("Per fibre diameter, dimensionless: a thicker strand of the same");
                    ImGui::TextDisabled("pigment is not darker.");
                    break;
            }

            // WHAT THE PIGMENT RESOLVED TO. Three authoring modes reach one
            // sigma_a, and the mode that is easy to author is the one whose
            // answer is least obvious — so the answer is shown for all three.
            {
                const GroomFibreParams resolved = MakeGroomFibreParams(MakeGroomFibreAuthoring(component));
                ImGui::Text("sigma_a: %.3f  %.3f  %.3f", resolved.SigmaA.r, resolved.SigmaA.g, resolved.SigmaA.b);
                const glm::vec3 albedo = GroomFibreAmbientResponse(resolved, 0.0f).Sum();
                ImGui::Text("Head-on albedo: %.3f  %.3f  %.3f", albedo.r, albedo.g, albedo.b);
            }

            ImGui::SeparatorText("Fibre");
            ImGui::DragFloat("Longitudinal roughness", &component.m_LongitudinalRoughness, 0.005f, 0.01f, 1.0f);
            ImGui::DragFloat("Azimuthal roughness", &component.m_AzimuthalRoughness, 0.005f, 0.01f, 1.0f);
            ImGui::DragFloat("Cuticle tilt (deg)", &component.m_TiltDegrees, 0.05f, 0.0f, 15.0f);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Shifts the R highlight by +2x and the TRT highlight by -4x this angle.\n"
                                  "Real hair measures 2-3 degrees; zero looks like plastic.");
            }
            ImGui::DragFloat("Index of refraction", &component.m_IndexOfRefraction, 0.005f, 1.01f, 3.0f);
            ImGui::DragFloat("Intensity", &component.m_Intensity, 0.01f, 0.0f, 64.0f);

            ImGui::SeparatorText("Quality");
            {
                int samples = static_cast<int>(component.m_HSamples);
                if (ImGui::SliderInt("Width samples", &samples, 1, 32))
                {
                    component.m_HSamples = static_cast<u32>(std::clamp(samples, 1, 32));
                }
                ImGui::TextDisabled("Per-fragment cost is linear in this. 4 is the measured default:");
                ImGui::TextDisabled("see docs/analysis/groom-fibre-scattering-1247.md, table 1.");
            }

            ImGui::SeparatorText("Diagnostics");
            {
                constexpr std::array<const char*, 7> kDebug{ "Full",          "R only",        "TT only",
                                                             "TRT only",      "Residual only", "Tangent frame",
                                                             "Multiple scattering" };
                static_assert(kDebug.size() == static_cast<sizet>(GroomFibreDebugMode::Count));
                int debug = static_cast<int>(component.m_DebugMode);
                if (ImGui::Combo("Show", &debug, kDebug.data(), static_cast<int>(kDebug.size())))
                {
                    component.m_DebugMode = static_cast<u8>(std::clamp(debug, 0, static_cast<int>(kDebug.size()) - 1));
                }
                ImGui::TextDisabled("A pale coat that looks wrong is almost always a TT that is too dim");
                ImGui::TextDisabled("or a TRT that is too bright, and the sum cannot tell you which.");
            } });

        // ── Groom surface binding (issue #1249) ────────────────────
        //
        // The panel's job here is to make a WRONG binding visible before it is
        // animated. A coat bound to the wrong body, or to a mesh whose topology
        // has moved since, looks perfectly fine in the bind pose and only comes
        // apart in motion — so every number this section shows is one that
        // separates those two cases while the character is standing still.
        // Dense-coat self-shadowing (#1248). Acceptance criterion 3 asks that
        // "representation resolution and update policy are inspectable", and
        // this section is the editor half of that: everything it shows is
        // either a knob that sets the policy or a live readout of what the
        // renderer actually did with it. A number that only appears in a log
        // is not inspectable.
        // ── Coat authoring (issue #1251) ───────────────────────────
        //
        // Criterion 3: "editor preview exposes group visibility, density, widths
        // and clumps with bounded runtime parameter edits."
        //
        // Two halves, and the split is the point. The GROUPS panel is READ-ONLY:
        // it shows what the cooked asset says each group is, because that is
        // authored in the DCC and baked, and a slider here that appeared to
        // change it would be a slider whose value is thrown away on the next
        // import. The OVERRIDES below it are the editable half, and every one is
        // a multiplier on the authored value with a hard range — which is what
        // "bounded" means.
        DrawComponent<GroomCoatComponent>("Groom Coat", entity, [entity](auto& component)
                                          {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is no coat to author. Add a "
                                   "Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }
            const GroomComponent& groomComponent = entity.GetComponent<GroomComponent>();
            if (!groomComponent.m_RenderStrands)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("The Groom component has Render Strands off, so this is authored but not "
                                   "drawn. Turn Render Strands on to see it.");
                ImGui::PopStyleColor();
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off builds the coat exactly as the cook produced it.\n"
                                  "That is the A/B control this feature's evidence is measured against.");
            }

            Ref<GroomAsset> groom = groomComponent.m_Groom != 0
                                        ? AssetManager::GetAsset<GroomAsset>(groomComponent.m_Groom)
                                        : nullptr;

            // ── The asset's own groups, read-only ────────────────
            ImGui::SeparatorText("Coat groups (from the asset)");
            if (!groom)
            {
                ImGui::TextDisabled("No groom asset resolved.");
            }
            else if (groom->GetGroupCoats().empty())
            {
                // NOT an error, and said plainly rather than left blank: a groom
                // cooked with no coat table is every group at identity, which is
                // a perfectly good coat — it just has no roles for the overrides
                // below to reach.
                ImGui::TextWrapped("This groom carries no coat table: every group is Unassigned at identity. "
                                   "Re-import it with group names the importer recognises (or a groom_role "
                                   "attribute) to give it an undercoat and guard hairs.");
            }
            else if (ImGui::BeginTable("##groomcoatgroups", 12,
                                       ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                           ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Group");
                ImGui::TableSetupColumn("Role");
                ImGui::TableSetupColumn("Curves");
                ImGui::TableSetupColumn("Density");
                ImGui::TableSetupColumn("Length");
                ImGui::TableSetupColumn("Width");
                ImGui::TableSetupColumn("Clump");
                // Coat authoring v4 (#1533), read-only like the rest: what the
                // asset was groomed with, cooked in section 9.
                ImGui::TableSetupColumn("Tint");
                ImGui::TableSetupColumn("Tip x"); // multiplies Tint at the tip (#1533)
                ImGui::TableSetupColumn("Curl");
                ImGui::TableSetupColumn("Wave");
                ImGui::TableSetupColumn("Stiffness");
                ImGui::TableHeadersRow();

                // A tint swatch, with its values in the tooltip. HDR because a
                // tint is a gain up to GroomCoatLimits::MaxTint, and a swatch
                // clamped at white would hide the difference between 1 and 3.
                const auto tintSwatch = [](const char* id, const glm::vec3& tint)
                {
                    ImGui::ColorButton(id, ImVec4(tint.r, tint.g, tint.b, 1.0f),
                                       ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_HDR |
                                           ImGuiColorEditFlags_Float,
                                       ImVec2(12.0f, 12.0f));
                };
                // Amplitude in millimetres at a frequency per metre, or a dash
                // for a group that neither curls nor waves ("either at zero is
                // the straight coat", GroomCoatGroupDesc).
                const auto shapeCell = [](f32 amplitude, f32 frequency)
                {
                    if (amplitude > 0.0f && frequency > 0.0f)
                    {
                        ImGui::Text("%.1f mm %.0f/m", static_cast<f64>(amplitude) * 1000.0,
                                    static_cast<f64>(frequency));
                    }
                    else
                    {
                        ImGui::TextDisabled("-");
                    }
                };

                // A groom may legally hold 65535 groups, and a widget per row of
                // that is the budget cpp-coding-quality.md §9 forbids. The
                // clipper virtualises it; a production groom has a handful of
                // groups, so this costs nothing in the normal case and bounds
                // the pathological one.
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(groom->GetGroupCount()));
                while (clipper.Step())
                {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    {
                        const auto groupIndex = static_cast<u16>(row);
                        const GroomCoatGroupDesc desc = groom->GetGroupCoat(groupIndex);
                        const auto& ranges = groom->GetGroupRanges();
                        ImGui::TableNextRow();
                        // Per row, so every row's swatches ("##hue", "##tint",
                        // "##tip") are distinct widgets rather than one ID
                        // repeated down the table.
                        ImGui::PushID(row);
                        ImGui::TableNextColumn();
                        // The colour the viewport preview draws this group in, so
                        // a row and a tuft on screen can be matched by eye.
                        const glm::vec3 hue = GroomGroupColor(groupIndex);
                        ImGui::ColorButton("##hue", ImVec4(hue.r, hue.g, hue.b, 1.0f),
                                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                                           ImVec2(12.0f, 12.0f));
                        ImGui::SameLine();
                        ImGui::TextUnformatted(groom->GetGroupNames()[groupIndex].c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(std::string(ToString(desc.GetRole())).c_str());
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", groupIndex < ranges.size() ? ranges[groupIndex].CurveCount : 0u);
                        ImGui::TableNextColumn();
                        ImGui::Text("%.2f", static_cast<f64>(desc.Density));
                        ImGui::TableNextColumn();
                        ImGui::Text("%.2f", static_cast<f64>(desc.Length));
                        ImGui::TableNextColumn();
                        ImGui::Text("%.2f", static_cast<f64>(desc.Width));
                        ImGui::TableNextColumn();
                        ImGui::Text("%.2f", static_cast<f64>(desc.Clump));
                        ImGui::TableNextColumn();
                        tintSwatch("##tint", desc.Tint);
                        ImGui::TableNextColumn();
                        tintSwatch("##tip", desc.TipTint);
                        ImGui::TableNextColumn();
                        shapeCell(desc.CurlRadius, desc.CurlFrequency);
                        ImGui::TableNextColumn();
                        shapeCell(desc.WaveAmplitude, desc.WaveFrequency);
                        ImGui::TableNextColumn();
                        ImGui::Text("x%.2f", static_cast<f64>(desc.StiffnessScale));
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }

            // ── Group visibility ─────────────────────────────────
            ImGui::SeparatorText("Group visibility");
            {
                u32 mask = component.m_RoleVisibilityMask;
                for (u32 role = 0; role < GroomCoatRoleCount; ++role)
                {
                    const u32 bit = 1u << role;
                    bool visible = (mask & bit) != 0u;
                    const std::string label(ToString(static_cast<GroomCoatRole>(role)));
                    if (ImGui::Checkbox(label.c_str(), &visible))
                    {
                        mask = visible ? (mask | bit) : (mask & ~bit);
                    }
                    if (role + 1u < GroomCoatRoleCount)
                    {
                        ImGui::SameLine();
                    }
                }
                component.m_RoleVisibilityMask = mask & ((1u << GroomCoatRoleCount) - 1u);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("A hidden role is removed from the strand BUILD, not discarded in the shader,\n"
                                  "so it costs no geometry and frees its share of the budget for the rest.");
            }

            // ── The two independent layers ───────────────────────
            ImGui::SeparatorText("Undercoat");
            ImGui::DragFloat("Density##under", &component.m_UndercoatDensity, 0.01f, 0.0f, 4.0f, "%.3f");
            ImGui::DragFloat("Length##under", &component.m_UndercoatLength, 0.01f, 0.05f, 8.0f, "%.3f");
            ImGui::DragFloat("Width##under", &component.m_UndercoatWidth, 0.01f, 0.05f, 8.0f, "%.3f");
            ImGui::DragFloat("Clump##under", &component.m_UndercoatClump, 0.01f, 0.0f, 4.0f, "%.3f");

            ImGui::SeparatorText("Guard hair");
            ImGui::DragFloat("Density##guard", &component.m_GuardDensity, 0.01f, 0.0f, 4.0f, "%.3f");
            ImGui::DragFloat("Length##guard", &component.m_GuardLength, 0.01f, 0.05f, 8.0f, "%.3f");
            ImGui::DragFloat("Width##guard", &component.m_GuardWidth, 0.01f, 0.05f, 8.0f, "%.3f");
            ImGui::DragFloat("Clump##guard", &component.m_GuardClump, 0.01f, 0.0f, 4.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Every value here MULTIPLIES what the group was groomed with, so one slider\n"
                                  "means the same thing on every animal. Only these two roles have runtime\n"
                                  "overrides: whiskers and long hair are authored in the asset, where a group\n"
                                  "of twelve strands has no useful density slider.");
            }

            // ── Regional maps ────────────────────────────────────
            ImGui::SeparatorText("Regional maps (sampled at the strand's root UV)");
            // Drag-and-drop from the content browser, the same shape every other
            // texture slot in this panel uses. A dropped asset that is not a
            // Texture2D is IGNORED rather than assigned: a handle to a mesh in a
            // map slot would read back as whatever bytes the readback returned.
            const auto textureSlot = [](const char* label, const char* id, AssetHandle& handle)
            {
                ImGui::Text("%s: %s", label, handle != 0 ? "Set" : "None");
                ImGui::SameLine();
                ImGui::Button((std::string("Drop##") + id).c_str(), ImVec2(60.0f, 0.0f));
                if (ImGui::BeginDragDropTarget())
                {
                    if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                    {
                        std::filesystem::path texPath = PathFromUtf8Payload(*payload);
                        if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                        {
                            if (auto const imported = assetManager->ImportAsset(texPath);
                                imported != 0 && AssetManager::GetAssetType(imported) == AssetType::Texture2D)
                            {
                                handle = imported;
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (handle != 0)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton((std::string("X##Clear") + id).c_str()))
                    {
                        handle = 0;
                    }
                }
            };
            textureSlot("Region map (R length, G density, B clump)", "GroomCoatRegion", component.m_RegionMap);
            textureSlot("Colour map (root-UV colour pattern)", "GroomCoatColor", component.m_ColorMap);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Both are read back to the CPU ONCE and sampled per strand, not per fragment:\n"
                                  "two of the region map's channels decide whether a strand exists and how long\n"
                                  "it is, which no fragment shader can answer.\n\n"
                                  "Use an UNCOMPRESSED 8-bit RGBA texture -- a BC-compressed one cannot be read\n"
                                  "back as RGBA8 and is refused with a warning in the log.");
            }

            // ── Variation ────────────────────────────────────────
            ImGui::SeparatorText("Variation");
            ImGui::DragFloat("Length jitter", &component.m_LengthJitter, 0.005f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat("Width jitter", &component.m_WidthJitter, 0.005f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat("Shade jitter", &component.m_ShadeJitter, 0.005f, 0.0f, 1.0f, "%.3f");
            ImGui::DragFloat("Clump cell size (UV)", &component.m_ClumpCellSize, 0.001f, 0.000244f, 0.25f, "%.4f");
            {
                int seed = static_cast<int>(component.m_VariationSeed);
                if (ImGui::DragInt("Variation seed", &seed, 1.0f, 0, 65535))
                {
                    component.m_VariationSeed = static_cast<u32>(std::max(0, seed));
                }
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Jitter is applied SYMMETRICALLY about the authored value from each strand's\n"
                                  "own hash, so turning it up varies the coat without lengthening it.\n\n"
                                  "The seed salts every hash: two animals sharing one groom asset are identical\n"
                                  "without it.");
            }

            // ── What the coat actually built ─────────────────────
            //
            // The same argument the budget readouts above make: a coat that came
            // out sparse because a role is hidden and one that came out sparse
            // because the budget bit look identical on screen, and the fix is
            // different. This says which.
            if (groom && groomComponent.m_RenderStrands)
            {
                ImGui::SeparatorText("Resulting build");
                GroomStrandBuildSettings build;
                build.MaxStrands = groomComponent.m_MaxRenderStrands;
                build.MaxSegments = groomComponent.m_MaxRenderSegments;
                build.GuidesOnly = groomComponent.m_GuidesOnly;
                GroomCoatSettings settings = MakeGroomCoatSettings(component);
                // The MAPS are deliberately not resolved for this readout: the
                // readback belongs to Scene, on the frame's own schedule, and
                // doing it from a panel would put a GPU readback in the middle
                // of the inspector. The plan is therefore the coat WITHOUT its
                // maps, and says so rather than quietly reporting the wrong
                // number as if it were the built one.
                build.CoatDigest = GroomCoatDigest(settings);
                const GroomCoatContext coat{ &settings, groom->GetGroupCoats() };
                const GroomStrandMeshStats plan = PlanGroomStrandMesh(*groom, build, &coat);
                ImGui::Text("%u of %u strands built, %u removed by the coat", plan.StrandsSelected,
                            plan.StrandsAvailable, plan.StrandsDroppedByCoat);
                if (ImGui::BeginTable("##groomcoatroles", 4,
                                      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_SizingStretchProp))
                {
                    ImGui::TableSetupColumn("Role");
                    ImGui::TableSetupColumn("Available");
                    ImGui::TableSetupColumn("Built");
                    ImGui::TableSetupColumn("Every");
                    ImGui::TableHeadersRow();
                    for (u32 role = 0; role < GroomCoatRoleCount; ++role)
                    {
                        if (plan.AvailableByRole[role] == 0u)
                        {
                            continue;
                        }
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(std::string(ToString(static_cast<GroomCoatRole>(role))).c_str());
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", plan.AvailableByRole[role]);
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", plan.SelectedByRole[role]);
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", plan.StrideByRole[role]);
                    }
                    ImGui::EndTable();
                }
                if (component.m_RegionMap != 0 || component.m_ColorMap != 0)
                {
                    ImGui::TextDisabled("(counts exclude the regional maps, which are sampled by the renderer)");
                }
            } });

        DrawComponent<GroomSimulationComponent>("Groom Simulation", entity, [entity](auto& component)
                                                {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is nothing to simulate. Add a "
                                   "Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }
            const GroomComponent& groomComponent = entity.GetComponent<GroomComponent>();
            if (!groomComponent.m_RenderStrands)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("The Groom component has Render Strands off, so this is authored but not "
                                   "drawn. Turn Render Strands on to see it.");
                ImGui::PopStyleColor();
            }
            if (!entity.HasComponent<GroomBindingComponent>())
            {
                // The one prerequisite that is a hard one, and it is worth
                // saying plainly: the guides are solved against the shape the
                // BINDING carries onto the body, so an unbound groom has nothing
                // for the solver to deviate from and Scene never steps it.
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This groom has no Groom Binding, so it is not simulated. The guides are "
                                   "solved against the pose the binding carries them into, and an unbound coat "
                                   "has none. Add a Groom Binding component.");
                ImGui::PopStyleColor();
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off draws the groomed coat exactly as it was before this feature.\n"
                                  "That is the A/B control the motion evidence is measured against, and it is\n"
                                  "also how the per-frame cost is taken to zero.");
            }

            // == The reset control (criterion 4) ==
            ImGui::SameLine();
            if (ImGui::Button("Reset now"))
            {
                // A COUNTER, not a flag the scene clears. Scene compares this
                // against the value it last saw, so the control works
                // identically from here, from a save game and from an MCP write
                // -- see GroomSimulationComponent::m_ResetKey.
                ++component.m_ResetKey;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Snaps every guide back to its groomed shape on the next frame, and emits\n"
                                  "zero motion for that frame. The same thing a teleport does.");
            }

            // == Solver ==
            ImGui::SeparatorText("Solver");
            {
                int model = static_cast<int>(component.m_Model);
                const char* const models[] = { "Follow the leader", "Dynamic follow the leader (default)",
                                               "Position-based distance" };
                if (ImGui::Combo("Model", &model, models, IM_ARRAYSIZE(models)))
                {
                    component.m_Model = static_cast<u8>(std::clamp(model, 0, IM_ARRAYSIZE(models) - 1));
                }
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The two follow-the-leader models preserve segment length EXACTLY, at any\n"
                                  "step size, because the pass is a projection rather than an iteration.\n"
                                  "Position-based distance leaves a residual that grows with the step, and is\n"
                                  "kept as the measurement reference -- see\n"
                                  "docs/analysis/groom-guide-simulation-1250.md.");
            }
            ImGui::DragFloat3("Gravity", &component.m_Gravity.x, 0.05f, -1000.0f, 1000.0f, "%.2f");
            ImGui::DragFloat("Stiffness", &component.m_Stiffness, 1.0f, 0.0f, 2000.0f, "%.1f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Acceleration back toward the GROOMED shape, per unit of offset.\n"
                                  "High holds the groom and only trembles; zero hangs off the body like wet\n"
                                  "rope. This is the difference between fur and hair.");
            }
            ImGui::DragFloat("Damping", &component.m_Damping, 0.1f, 0.0f, 60.0f, "%.2f");
            ImGui::DragFloat("Velocity correction", &component.m_VelocityCorrection, 0.01f, 0.0f, 1.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("How much of the momentum the length projection removes is handed back.\n"
                                  "Zero turns Dynamic follow-the-leader into plain follow-the-leader, which is\n"
                                  "why they are one code path; one rings.");
            }
            ImGui::DragFloat("Fixed step (Hz)", &component.m_FixedHz, 1.0f, 15.0f, 480.0f, "%.0f");
            {
                int substeps = static_cast<int>(component.m_MaxSubsteps);
                if (ImGui::DragInt("Max substeps", &substeps, 0.1f, 1, 8))
                {
                    component.m_MaxSubsteps = static_cast<u32>(std::clamp(substeps, 1, 8));
                }
                int iterations = static_cast<int>(component.m_Iterations);
                if (ImGui::DragInt("Iterations (PBD only)", &iterations, 0.1f, 1, 16))
                {
                    component.m_Iterations = static_cast<u32>(std::clamp(iterations, 1, 16));
                }
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The coat integrates at the fixed step whatever the frame rate is.\n"
                                  "Arrears past (Max substeps / Fixed step) seconds are DROPPED and reported,\n"
                                  "never integrated -- a four-second alt-tab must not run 240 steps.");
            }
            ImGui::DragFloat("Stretch tolerance", &component.m_StretchTolerance, 0.0005f, 0.0001f, 0.5f, "%.4f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The DECLARED length tolerance, as a fraction of rest length. A contract,\n"
                                  "not a quality slider: the readout below reports the measured worst case\n"
                                  "against it, and the tests fail when the measurement exceeds it.");
            }
            ImGui::DragFloat("Teleport distance", &component.m_TeleportDistance, 0.05f, 0.001f, 1000.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("World units this entity may move in one frame before the frame is a CUT.\n"
                                  "On a cut the coat is re-seeded at its groomed shape instead of being\n"
                                  "dragged across the level by its own length constraint.");
            }

            // == Body collision ==
            ImGui::SeparatorText("Body collision");
            ImGui::Checkbox("Collide", &component.m_Collide);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The proxy is FITTED from the bound body's own vertices, one capsule per\n"
                                  "bone -- there is no rig to place. The two sliders below are what stands in\n"
                                  "for hand placement; see docs/agent-rules/groom-guide-simulation.md.");
            }
            ImGui::DragFloat("Radius scale", &component.m_ColliderRadiusScale, 0.01f, 0.0f, 100.0f, "%.3f");
            ImGui::DragFloat("Padding", &component.m_ColliderPadding, 0.001f, 0.0f, 1000.0f, "%.4f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Collision is resolved BEFORE the length projection, so length is exact and\n"
                                  "a particle may end a step a fraction of a segment inside the proxy.\n"
                                  "Padding is the shell that buys that back.");
            }
            ImGui::DragFloat("Friction", &component.m_ColliderFriction, 0.01f, 0.0f, 1.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Tangential velocity retained on contact. 0 is fur sticking to skin,\n"
                                  "1 is a frictionless slide.");
            }

            // == Per-group budgets (criterion 4) ==
            ImGui::SeparatorText("Guide budget, per role");
            {
                const auto budget = [](const char* label, u32& value)
                {
                    int guides = static_cast<int>(value);
                    if (ImGui::DragInt(label, &guides, 1.0f, 0, 65536))
                    {
                        value = static_cast<u32>(std::clamp(guides, 0, 65536));
                    }
                };
                budget("Unassigned##guides", component.m_MaxGuidesUnassigned);
                budget("Undercoat##guides", component.m_MaxGuidesUndercoat);
                budget("Guard hair##guides", component.m_MaxGuidesGuardHair);
                budget("Whisker##guides", component.m_MaxGuidesWhisker);
                budget("Long hair##guides", component.m_MaxGuidesLongHair);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("A STRIDE over the role's guides, never the first N: taking the first N\n"
                                  "takes one end of the pelt and leaves the other side of the animal still.\n\n"
                                  "Zero means the role is not simulated at all, which is a legitimate choice\n"
                                  "for an undercoat that never leaves the skin -- it is NOT a stride of one.");
            }

            // == Debug views (criterion 4) ==
            ImGui::SeparatorText("Debug view");
            {
                int view = static_cast<int>(component.m_DebugView);
                const char* const views[] = { "None", "Guides", "Colliders", "Guides and colliders" };
                if (ImGui::Combo("Show", &view, views, IM_ARRAYSIZE(views)))
                {
                    component.m_DebugView = static_cast<u8>(std::clamp(view, 0, IM_ARRAYSIZE(views) - 1));
                }
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Gated on the editor's debug-draw flags like every other component\n"
                                  "visualisation, so a capture turns it off.");
            }

            // == What the guide set actually is ==
            //
            // The same argument the coat's build readout makes: a coat that does
            // not move because its groom has no guides and one that does not
            // move because a role's budget is zero look identical on screen, and
            // the fix is different. This says which.
            if (Ref<GroomAsset> groom = groomComponent.m_Groom != 0
                                            ? AssetManager::GetAsset<GroomAsset>(groomComponent.m_Groom)
                                            : nullptr)
            {
                ImGui::SeparatorText("Guides in this groom");
                ImGui::Text("%u guide curves of %u", groom->GetGuideCount(), groom->GetCurveCount());
                if (groom->GetGuideCount() == 0u)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("This groom was exported with no guide curves, so nothing can be "
                                       "simulated. Re-export it with a guide set.");
                    ImGui::PopStyleColor();
                }
            }

            // == What the solver actually did, last frame ==
            //
            // Criterion 1 is stated as a TOLERANCE, so its evidence is a NUMBER
            // and it belongs beside the slider that declares it: a coat that is
            // slightly rubbery looks exactly like a coat that is not, and the
            // only place the difference exists is here.
            if (const GroomRenderPass* pass = Renderer3D::GetGroomRenderPass())
            {
                const GroomRenderStats& stats = pass->GetStats();
                ImGui::SeparatorText("Last frame");
                if (stats.GroomsSimulated == 0u)
                {
                    ImGui::TextDisabled("Not simulated this frame.");
                }
                else
                {
                    ImGui::Text("%u guides / %u particles, %u strands interpolated (%u unguided)",
                                stats.GuidesSimulated, stats.GuidePointsSimulated, stats.StrandsSimulated,
                                stats.StrandsUnguided);
                    ImGui::Text("%u fixed steps, %u contacts resolved", stats.SimulationSteps,
                                stats.SimulationContacts);
                    if (stats.GuidesWithHeldRoots > 0u)
                    {
                        // A guide solved against its bind pose while its
                        // neighbours move looks exactly like a guide that is
                        // not moving, so the number is the only way to see it.
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::Text("%u guide(s) held at the bind pose: the body has degenerate "
                                    "triangles under their roots",
                                    stats.GuidesWithHeldRoots);
                        ImGui::PopStyleColor();
                    }
                    if (stats.GuidesStiffnessCapped > 0u)
                    {
                        // A group scaled stiffer than this step rate can carry
                        // is solved at the step's ceiling instead (#1533), and
                        // looks exactly like a group authored softer.
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::Text("%u guide(s) held to the stability ceiling: their group's stiffness scale "
                                    "is too stiff for this Fixed Hz",
                                    stats.GuidesStiffnessCapped);
                        ImGui::PopStyleColor();
                    }
                    const f32 stretch = std::abs(stats.WorstStretchRatio - 1.0f);
                    const bool inContract = stretch <= stats.DeclaredStretchTolerance;
                    if (!inContract)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.3f, 1.0f));
                    }
                    ImGui::Text("Worst stretch %.5f of a declared %.5f", static_cast<f64>(stretch),
                                static_cast<f64>(stats.DeclaredStretchTolerance));
                    if (!inContract)
                    {
                        ImGui::PopStyleColor();
                    }
                    ImGui::Text("Worst deviation from the groom: %.4f world units",
                                static_cast<f64>(stats.WorstRestDeviation));
                    if (stats.SimulationStepsClamped)
                    {
                        // A coat permanently in arrears looks fine in a still
                        // frame and lags the body by a constant offset in
                        // motion, which reads as a binding error. This line is
                        // the only place anyone finds out.
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::TextWrapped("The catch-up bound DROPPED simulation time this frame. Raise Max "
                                           "substeps, lower the fixed step, or accept that the coat lags.");
                        ImGui::PopStyleColor();
                    }
                    if (stats.SimulationReseeds > 0u)
                    {
                        ImGui::TextDisabled("%u groom(s) re-seeded this frame (teleport, budget change or reset).",
                                            stats.SimulationReseeds);
                    }
                }
            } });

        DrawComponent<GroomCoatShadowComponent>("Groom Coat Shadow", entity, [entity](auto& component)
                                                {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is no coat to shadow. Add a "
                                   "Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }
            if (!entity.GetComponent<GroomComponent>().m_RenderStrands)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("The Groom component has Render Strands off, so this is authored but not "
                                   "drawn. Turn Render Strands on to see it.");
                ImGui::PopStyleColor();
            }
            if (!entity.HasComponent<GroomFibreComponent>())
            {
                // NOT an error: an unlit coat is a legitimate state. But coat
                // shadowing modulates the LIGHTING, and #1246's neutral ramp
                // has no lighting to modulate, so this component would author a
                // volume nothing reads.
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This groom has no Groom Fibre Material, so it renders the neutral ramp and "
                                   "there is no lighting for the coat shadow to attenuate.");
                ImGui::PopStyleColor();
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off renders the unshadowed coat the fibre material shipped (#1247).\n"
                                  "That is the A/B control this feature's evidence is measured against, not a\n"
                                  "performance switch.");
            }
            ImGui::BeginDisabled(!component.m_Enabled);
            ImGui::Checkbox("Multiple scattering", &component.m_MultipleScattering);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("Dual scattering (#1533): the light the coat's other fibres forward and scatter\n"
                                  "back. It is what makes a pale coat golden rather than grey in its depths.\n"
                                  "Off treats every fibre crossing as an opaque, colourless occluder. Needs the\n"
                                  "coat shadow on: the volume is what counts the fibres.");
            }
            ImGui::BeginDisabled(!component.m_Enabled);
            ImGui::Checkbox("Bake at rest", &component.m_BakeAtRest);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("Bake the volume once, from the coat at rest, and look each strand up at its own\n"
                                  "bind-pose point, turned with its root (#1533). Exact for whatever the body carries\n"
                                  "whole and free after the first frame; where a limb moves against its neighbours,\n"
                                  "their fur shadows each other as it did at rest. Off rebakes from the drawn pose\n"
                                  "as the body moves, which costs a CPU pass over every segment. Needs a bound,\n"
                                  "GPU-deformed coat; any other keeps the pose bake.");
            }

            ImGui::SeparatorText("Representation");
            {
                constexpr std::array<const char*, 4> kModes{ "None", "Density volume (isotropic)",
                                                             "Density volume (anisotropic)",
                                                             "Deep opacity map (measured, REJECTED - renders unshadowed)" };
                int mode = static_cast<int>(component.m_Mode);
                if (ImGui::Combo("Mode", &mode, kModes.data(), static_cast<int>(kModes.size())))
                {
                    if (GroomCoatShadow::IsValidCoatShadowMode(mode))
                    {
                        component.m_Mode = static_cast<u8>(mode);
                    }
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Anisotropic is what the bake-off selected: it was the most accurate\n"
                                      "candidate in every case measured, and it is light-independent, so an\n"
                                      "animated light costs no rebuilds. The deep opacity map was measured and\n"
                                      "rejected -- see docs/analysis/groom-coat-self-shadowing-1248.md.");
                }
            }

            ImGui::DragFloat("Fibre opacity", &component.m_Kappa, 0.01f, 0.0f, 16.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("How opaque one fibre is to direct light. Dimensionless: 1.0 means a\n"
                                  "single fibre crossing passes 1/e of the light through it.\n\n"
                                  "This is NOT the pigment. The fibre material already absorbs light inside\n"
                                  "each strand; this is the geometric occlusion between strands, and keeping\n"
                                  "them apart is what stops a coloured coat being darkened twice.");
            }

            ImGui::SeparatorText("Resolution and update policy");
            {
                int resolution = static_cast<int>(component.m_Resolution);
                if (ImGui::DragInt("Voxels (longest axis)", &resolution, 1.0f, 8, 256))
                {
                    component.m_Resolution = static_cast<u32>(std::clamp(resolution, 8, 256));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("64 is MEASURED, and finer is WORSE. Below about two strand spacings a\n"
                                      "voxel holds one strand or none, so what it stores is a sample rather\n"
                                      "than an average and the volume aliases against the coat -- 128 scored\n"
                                      "worse than 64 on the reference pelt while costing eight times the\n"
                                      "memory.");
                }

                ImGui::DragFloat("March step (voxels)", &component.m_StepVoxels, 0.05f, 0.25f, 8.0f, "%.2f");
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("3 is measured too, and a coarser march is not a compromise: it was at\n"
                                      "or within noise of the error minimum on both reference coats and cost\n"
                                      "a third of the taps of a one-voxel march. Past about four it degrades\n"
                                      "sharply on a dense coat.");
                }

                int lodSteps = static_cast<int>(component.m_MaxLodSteps);
                if (ImGui::DragInt("Max LOD halvings", &lodSteps, 1.0f, 0, 6))
                {
                    component.m_MaxLodSteps = static_cast<u32>(std::clamp(lodSteps, 0, 6));
                }
                ImGui::DragFloat("Full detail at (px)", &component.m_PixelSizeForLod0, 1.0f, 16.0f, 4096.0f, "%.0f");
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Apparent coat height, in pixels, at which the full resolution is used.\n"
                                      "Below it the volume halves once per octave, with three frames of\n"
                                      "hysteresis before COARSENING so a coat sitting on a boundary cannot\n"
                                      "rebuild every frame. Refining is immediate.");
                }

                int minResolution = static_cast<int>(component.m_MinResolution);
                if (ImGui::DragInt("Resolution floor", &minResolution, 1.0f, 4, 64))
                {
                    component.m_MinResolution = static_cast<u32>(std::clamp(minResolution, 4, 64));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Below this the volume resolves nothing, so the coat falls back to\n"
                                      "unshadowed with a counted reason rather than marching a tiny grid to\n"
                                      "produce noise at full price.");
                }
            }

            // ── What the renderer ACTUALLY did ──────────────────────────
            //
            // The knobs above are a request. These lines are the answer, read
            // back from the pass, and they are the half of "inspectable" that
            // matters: a coat that is not being shadowed says so here, with a
            // reason, instead of just looking flat.
            ImGui::SeparatorText("Live");
            if (const GroomRenderPass* pass = Renderer3D::GetGroomRenderPass())
            {
                const GroomCoatShadowStats& stats = pass->GetStats().CoatShadow;
                ImGui::Text("Shadowed grooms: %u   fallback: %u   unshadowed by choice: %u", stats.ShadowedGrooms,
                            stats.FallbackGrooms, stats.UnshadowedByChoice);
                ImGui::Text("Resolution in force: %u (LOD step %u)", stats.ResolutionInForce, stats.LodStepInForce);
                ImGui::Text("Resident volumes: %.2f MiB", static_cast<double>(stats.ResidentBytes) / (1024.0 * 1024.0));
                // Rebuilds is the update policy made visible. A static coat
                // under a moving light should sit at ZERO -- the volume is
                // light-independent -- and anything else is the policy
                // thrashing, which is the flicker criterion's failure mode
                // showing up as a number before it shows up as a picture.
                ImGui::Text("Rebuilds this frame: %u   oldest bake: %u frames", stats.Rebuilds, stats.MaxAgeFrames);
                // A BOUND coat (#1426) rebakes from its drawn pose when it
                // drifts past the policy's bound, so on a moving body the
                // rebuild count follows the motion and the drift is the
                // shadow's lag, in voxels.
                ImGui::Text("Bound coats: %u rebakes, %.2f voxels of drift in use, %.2f ms baking",
                            stats.DeformedRebakes, static_cast<double>(stats.MaxDriftVoxels),
                            static_cast<double>(stats.BakeMicroseconds) / 1000.0);
                // #1594: a herd shares one rest bake per step, and a frame
                // makes at most the budget's bakes; the rest wait and draw the
                // volume they hold, which is a stale volume and so is shown.
                ImGui::Text("Shared rest bakes: %u resident, %u taken this frame", stats.SharedVolumes,
                            stats.SharedBakesReused);
                ImGui::Text("Rebuild budget %u/frame: %u deferred (%u drawn stale), %u forced by drift, %u waiting, "
                            "oldest %u frames",
                            stats.RebuildBudget, stats.RebuildsDeferred, stats.DrawnFromDeferredVolume,
                            stats.RebuildsForced, stats.RebuildsWaiting, stats.OldestRebuildWaitFrames);
                // #1818: a drift rebake past the frame's bake-time budget
                // waits within the stale bound; the lag it carries is shown.
                ImGui::Text("Bake budget %.1f ms/frame: %u drift rebake(s) waiting (up to %.2f voxels), %u forced over "
                            "it, %u settled",
                            static_cast<double>(stats.BakeBudgetMicroseconds) / 1000.0, stats.DriftRebakesDeferred,
                            static_cast<double>(stats.MaxDeferredDriftVoxels), stats.DriftRebakesForcedOverBudget,
                            stats.DriftRebakesSettled);

                const GroomCoatShadowFallbackReason reason = stats.DominantFallbackReason();
                if (reason != GroomCoatShadowFallbackReason::None)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("%s", Describe(reason).data());
                    ImGui::PopStyleColor();
                }
            }
            else
            {
                ImGui::TextDisabled("The groom pass has not run yet.");
            } });

        DrawComponent<CrowdAnimationComponent>("Crowd Animation", entity, [](auto& component)
                                               {
            ImGui::TextWrapped("Uses the actor's clip and Instanced Mesh placements. Each placement's Custom value offsets its animation in cycles.");
            ImGui::DragFloat("Near diameter (px)", &component.m_NearPixels, 0.25f, 1.0f, 4096.0f, "%.1f");
            ImGui::DragFloat("Far diameter (px)", &component.m_FarPixels, 0.25f, 1.0f, component.m_NearPixels, "%.1f");
            ImGui::SliderFloat("LOD hysteresis", &component.m_Hysteresis, 0.0f, 0.45f);
            ImGui::TextUnformatted("Shadow cascades (CSM)");
            for (u32 c = 0; c < 4; ++c)
            {
                if (c > 0)
                    ImGui::SameLine();
                const u32 bit = 1u << c;
                bool enabled = (component.m_ShadowCascadeMask & bit) != 0u;
                char label[16];
                std::snprintf(label, sizeof(label), "C%u##CrowdShadow", c);
                if (ImGui::Checkbox(label, &enabled))
                {
                    if (enabled)
                        component.m_ShadowCascadeMask |= bit;
                    else
                        component.m_ShadowCascadeMask &= ~bit;
                }
            } });

        DrawComponent<AnimalBudgetComponent>("Animal Budget", entity, [entity](auto& component)
                                             {
            ImGui::TextWrapped("Enters this animal into the population budget (#1258), which shares one frame's "
                               "work out among every animal that carries this component.");

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off removes this animal from the population budget entirely: it then runs\n"
                                  "at whatever its own distance ladders ask for, which is the pre-#1258\n"
                                  "frame.\n\n"
                                  "This is the per-entity control. The population-wide allowance comes\n"
                                  "from the QUALITY TIER, which writes RendererSettings::\n"
                                  "AnimalFrameBudgetUnits -- there is deliberately no second global\n"
                                  "slider for it, because two places to set one budget is how the two\n"
                                  "end up disagreeing.");
            }

            static const char* kRoleNames[] = { "Hero", "Featured", "Background" };
            int role = static_cast<int>(component.m_Role);
            if (role < 0 || role >= IM_ARRAYSIZE(kRoleNames))
            {
                role = 2;
            }
            if (ImGui::Combo("Role", &role, kRoleNames, IM_ARRAYSIZE(kRoleNames)))
            {
                component.m_Role = static_cast<u8>(role);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Who gives way when the frame cannot afford everyone. Background yields\n"
                                  "first and is driven to its caps before any Featured animal is touched;\n"
                                  "a Hero is never coarsened at all while Protect Hero is set, and a\n"
                                  "population that cannot be served with the hero at full rate is REPORTED\n"
                                  "rather than absorbed by quietly softening it.\n\n"
                                  "Authored, not derived from distance: a hero is still the hero when it\n"
                                  "walks away from camera.");
            }

            ImGui::DragFloat("Fastest bone motion (m/frame)", &component.m_FullRateMotionMetres, 0.005f, 0.0f, 100.0f,
                             "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("How far this animal's fastest bone travels in ONE full-rate frame at 60 Hz,\n"
                                  "over its whole clip set -- a sprint cycle, not the current gait.\n\n"
                                  "This is what bounds the animation tick rate: an animal ticked at 1/2^k\n"
                                  "moves 2^k times as far between poses, and that is invisible exactly\n"
                                  "while the on-screen displacement stays under Max pose step. Authored\n"
                                  "rather than measured because measuring it needs the pose evaluated --\n"
                                  "the very work the budget exists to skip.\n\n"
                                  "Too LOW and a distant animal judders. Too high and it never gets a rate\n"
                                  "reduction at all.");
            }

            ImGui::SeparatorText("Caps (halvings this animal will accept)");
            // THROUGH A LOCAL int AND std::clamp, never a reinterpret_cast of
            // the u32. DragInt does NOT clamp Ctrl+click text entry without
            // ImGuiSliderFlags_AlwaysClamp, so typing -1 into a field aliased
            // onto a u32 stores 4294967295 — which the scheduler then clamps to
            // its MAXIMUM step. Entering the smallest possible value would
            // select the largest possible cap, which is the exact opposite of
            // what the author asked for and looks like the budget ignoring them.
            const auto dragStep = [](const char* label, u32& value)
            {
                int scratch = static_cast<int>(value);
                if (ImGui::DragInt(label, &scratch, 0.1f, 0, 16))
                {
                    value = static_cast<u32>(std::clamp(scratch, 0, 16));
                }
            };
            dragStep("Deformation", component.m_MaxDeformationSteps);
            dragStep("Simulation", component.m_MaxSimulationSteps);
            dragStep("Visibility", component.m_MaxVisibilitySteps);
            dragStep("Shadow", component.m_MaxShadowSteps);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Four numbers rather than one because the axes degrade differently and are\n"
                                  "noticed differently: thinned guides look identical until the animal\n"
                                  "moves, thinned strands are visible standing still, and a quarter-rate\n"
                                  "skeleton is invisible at distance and judder up close.");
            }

            // ── What the budget actually did to this animal, live ─────────
            //
            // THE INPUT BESIDE THE ANSWER. Without this the panel shows what
            // was authored and the viewport shows the result, and the only way
            // to connect them is to guess -- which is how "the budget is
            // ignoring my caps" gets reported when the real answer is that the
            // population fits and nothing needed coarsening at all.
            ImGui::SeparatorText("This frame");
            const Scene* scene = entity.GetScene();
            const AnimalSchedule* schedule = nullptr;
            if (scene != nullptr)
            {
                const auto& schedules = scene->GetAnimalSchedules();
                if (const auto it = schedules.find(entity.GetUUID()); it != schedules.end())
                {
                    schedule = &it->second;
                }
            }

            if (schedule == nullptr)
            {
                ImGui::TextDisabled("Not scheduled this frame (budget disabled, or the scene is not being ticked).");
            }
            else
            {
                ImGui::Text("Apparent size: %.0f px", static_cast<double>(schedule->PixelSize));
                ImGui::Text("Outcome: %s", ToString(schedule->Outcome).data());
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("AtDesired  - running at exactly what its own ladder asked for.\n"
                                      "Coarsened  - the budget took work away.\n"
                                      "CapHeld    - the budget wanted more and a floor, the pose-step bound\n"
                                      "             or the hero rule refused. With Budget exceeded set, this\n"
                                      "             is a population that has outgrown its caps.\n"
                                      "HeldByHyst - a coarsening is pending but the hold has not elapsed.");
                }
                for (sizet a = 0; a < AnimalWorkAxisCount; ++a)
                {
                    ImGui::Text("  %-12s step %u  (%.1f%% of full rate)",
                                ToString(static_cast<AnimalWorkAxis>(a)).data(), schedule->Step[a],
                                static_cast<double>(schedule->Fraction[a] * 100.0f));
                }
                ImGui::Text("Estimated cost: %.0f units", static_cast<double>(schedule->EstimatedCostUnits));
            }

            if (scene != nullptr)
            {
                const AnimalSchedulerStats& stats = scene->GetAnimalSchedulerStats();
                ImGui::SeparatorText("Population");
                ImGui::Text("Animals: %u  at desired %u  coarsened %u  cap-held %u", stats.AnimalsConsidered,
                            stats.AnimalsAtDesired, stats.AnimalsCoarsened, stats.AnimalsCapHeld);
                ImGui::Text("Cost: %.0f / %.0f units", static_cast<double>(stats.EstimatedCostUnits),
                            static_cast<double>(stats.FrameBudgetUnits));
                ImGui::Text("Worst starvation streak: %u frames", stats.MaxStarvedFrames);
                if (stats.BudgetExceeded)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.2f, 1.0f));
                    ImGui::TextWrapped("Budget exceeded: every animal that could give way is at its cap and the "
                                       "frame still does not fit. The hero is being left at full rate rather "
                                       "than quietly softened -- raise the frame budget, raise the caps, or "
                                       "reduce the population.");
                    ImGui::PopStyleColor();
                }
                if (stats.AnimalsAtVisibilityFloor > 0u)
                {
                    ImGui::TextDisabled("%u coat(s) held at the strand floor.", stats.AnimalsAtVisibilityFloor);
                }
                if (stats.AnimalsAtPoseStepCap > 0u)
                {
                    ImGui::TextDisabled("%u animal(s) refused a rate reduction by the pose-step bound.",
                                        stats.AnimalsAtPoseStepCap);
                }

                // ── The frame-time TAIL, not the mean (criterion 4) ───────
                //
                // Shown here, beside the budget that moves it, because the two
                // are only meaningful together: amortising a population's work
                // across frames does not remove it, and badly phased it makes
                // p99 WORSE while every average improves. A reader watching the
                // mean would call that an improvement.
                ImGui::SeparatorText("Frame time (last 10 s)");
                constexpr f32 kSixtyHzMs = 1000.0f / 60.0f;
                const FrameTimeTailStats tail = scene->GetFrameTimeTail(kSixtyHzMs);
                if (tail.SampleCount == 0u)
                {
                    ImGui::TextDisabled("No frames recorded yet.");
                }
                else
                {
                    ImGui::Text("p50 %.2f   p95 %.2f   p99 %.2f   max %.2f ms", static_cast<double>(tail.P50Ms),
                                static_cast<double>(tail.P95Ms), static_cast<double>(tail.P99Ms),
                                static_cast<double>(tail.MaxMs));
                    ImGui::Text("mean %.2f ms over %u frames   %u over %.1f ms", static_cast<double>(tail.MeanMs),
                                tail.SampleCount, tail.OverBudgetFrames, static_cast<double>(tail.BudgetMs));
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("The COUNT is beside the percentiles on purpose: at a 600-frame\n"
                                          "window p99 is six frames, so the percentile alone cannot tell one\n"
                                          "bad frame from six -- and six is a visible stutter while one is\n"
                                          "not.");
                    }
                }
            } });

        DrawComponent<AnimalPathComponent>("Animal Path", entity, [](auto& component)
                                           {
            ImGui::TextWrapped("A seeded, closed-form trajectory. The position is computed FROM the elapsed time "
                               "rather than accumulated into it, so the same scene reproduces bit for bit at any "
                               "frame rate -- which is what makes a population measurable.");

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            ImGui::Checkbox("Orient to path", &component.m_FaceAlongMotion);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Yaw the animal along its own velocity, from the analytic derivative rather\n"
                                  "than a difference between two sampled frames -- a difference is undefined\n"
                                  "on a paused frame and noisy at low speed, which reads as an animal\n"
                                  "spinning while standing still.\n\n"
                                  "Off leaves the authored rotation alone, which is what a hand-posed hero\n"
                                  "wants.");
            }
            ImGui::Checkbox("Follow terrain", &component.m_FollowTerrain);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Stand the animal on the terrain under its path each tick, sampled at its\n"
                                  "world position. Off a terrain it keeps its height, with a warning.");
            }

            ImGui::SeparatorText("Figure");
            ImGui::DragFloat("Radius X (m)", &component.m_RadiusX, 0.1f, 0.0f, 10000.0f, "%.2f");
            ImGui::DragFloat("Radius Z (m)", &component.m_RadiusZ, 0.1f, 0.0f, 10000.0f, "%.2f");
            ImGui::DragFloat("Rate X (rad/s)", &component.m_RateX, 0.01f, -100.0f, 100.0f, "%.3f");
            ImGui::DragFloat("Rate Z (rad/s)", &component.m_RateZ, 0.01f, -100.0f, 100.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("A Lissajous figure, not a circle, and deliberately: a herd on circles holds\n"
                                  "every animal at a constant distance from the camera, so the distance\n"
                                  "ladders never move and the budget is never exercised. The population\n"
                                  "would look busy and measure nothing.\n\n"
                                  "Unequal rates also stop the herd re-synchronising into a line.");
            }
            ImGui::DragFloat("Phase X (rad)", &component.m_PhaseX, 0.01f, -1000.0f, 1000.0f, "%.3f");
            ImGui::DragFloat("Phase Z (rad)", &component.m_PhaseZ, 0.01f, -1000.0f, 1000.0f, "%.3f");

            ImGui::SeparatorText("State");
            ImGui::Text("Elapsed: %.2f s", static_cast<double>(component.m_ElapsedSeconds));
            if (component.m_HasOrigin)
            {
                ImGui::Text("Origin: %.2f, %.2f, %.2f", static_cast<double>(component.m_OriginX),
                            static_cast<double>(component.m_OriginY), static_cast<double>(component.m_OriginZ));
            }
            else
            {
                ImGui::TextDisabled("Origin is captured from this entity's translation on the first tick.");
            }
            if (ImGui::Button("Reset to start"))
            {
                component.m_ElapsedSeconds = 0.0f;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Puts the animal back at the start of its figure. Because the position is a\n"
                                  "closed form of the elapsed time, this is the whole of the path's state --\n"
                                  "there is no accumulated drift to clear.");
            } });

        DrawComponent<GroomSceneShadowComponent>("Groom Scene Shadow", entity, [entity](auto& component)
                                                 {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is no coat to route into the "
                                   "scene's shadows. Add a Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }
            if (!entity.GetComponent<GroomComponent>().m_RenderStrands)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("The Groom component has Render Strands off, so this is authored but the "
                                   "coat neither casts nor receives. Turn Render Strands on to see it.");
                ImGui::PopStyleColor();
            }

            ImGui::SeparatorText("Directions");
            ImGui::Checkbox("Cast shadows", &component.m_CastShadows);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Hair -> body and scene. Rasterises the coat from the light into every\n"
                                  "technique the frame is running: the CSM cascades or the Virtual Shadow\n"
                                  "Map's clip levels for the sun, and for point and spot lights the VSM's\n"
                                  "local-light layers when its Local Lights are on, the atlas otherwise.");
            }
            ImGui::Checkbox("Receive shadows", &component.m_ReceiveShadows);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Body and scene -> hair. Samples the scene's shadow term in the strand\n"
                                  "shader, at the coat's LIGHT-EXIT point rather than at the fragment, so a\n"
                                  "coat that is also a caster is not shadowed by itself twice.\n"
                                  "\n"
                                  "The two are separate switches so an A/B of one is a measurement of that\n"
                                  "one rather than a picture of both.");
            }

            ImGui::SeparatorText("Light-space width");
            ImGui::DragFloat("Width floor (texels)", &component.m_ShadowWidthTexels, 0.05f, 0.0f, 16.0f, "%.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("How wide a strand is rasterised from the light, at minimum, in texels of\n"
                                  "the shadow target.\n"
                                  "\n"
                                  "ONE TEXEL IS THE DERIVATION, not a taste: a 70 um hair against a cascade\n"
                                  "texel of a few centimetres is about a thousandth of a texel wide, so\n"
                                  "rasterised honestly it crosses a texel centre essentially never and the\n"
                                  "whole coat casts nothing.\n"
                                  "\n"
                                  "Zero turns the floor off, which is the A/B control that shows what is\n"
                                  "being bought. Above one thickens the shadow -- and costs occlusion,\n"
                                  "because a widened strand casts an OPAQUE shadow: a depth target has no\n"
                                  "alpha to weight, and a hashed discard would be a stochastic technique\n"
                                  "with nothing to converge it.");
            }

            // ── What the renderer ACTUALLY did ──────────────────────────
            //
            // A caster family reaches a technique only if somebody wired it
            // there, and NOTHING detects the gap -- the frame renders, every
            // other caster keeps its shadow, and the missing one reads as a
            // lighting or bias problem. A per-technique draw count next to the
            // caster count is what detects it, and it has to be here rather
            // than in a log because the question is asked in front of the
            // viewport.
            ImGui::SeparatorText("Live");
            if (const GroomRenderPass* pass = Renderer3D::GetGroomRenderPass())
            {
                const GroomShadowCasterStats& stats = pass->GetStats().SceneShadow;
                if (stats.GroomsAskedToCast == 0u)
                {
                    ImGui::TextDisabled("No groom asked to cast this frame.");
                }
                else
                {
                    ImGui::Text("Casting: %u of %u groom(s) that asked", stats.GroomsCasting,
                                stats.GroomsAskedToCast);
                    if (stats.GroomsWithoutGeometry > 0u)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                        ImGui::Text("%u groom(s) asked to cast and produced NO geometry -- an empty build "
                                    "or a budget that selected nothing.",
                                    stats.GroomsWithoutGeometry);
                        ImGui::PopStyleColor();
                    }
                    ImGui::Text("Draws: %u cascade, %u virtual-shadow level, %u virtual-shadow local layer, %u atlas",
                                stats.CascadeDraws, stats.VirtualShadowLevelDraws, stats.VirtualShadowLocalLayerDraws,
                                stats.AtlasDraws);
                    // Each view casts the share of a coat its width floor allows
                    // (#1533 E1); the whole count is what casting every strand
                    // into every view would have drawn.
                    if (stats.SegmentsWhole > 0u)
                    {
                        ImGui::Text("Segments cast: %llu of %llu (%.0f%%)",
                                    static_cast<unsigned long long>(stats.SegmentsCast),
                                    static_cast<unsigned long long>(stats.SegmentsWhole),
                                    100.0 * static_cast<f64>(stats.SegmentsCast) /
                                        static_cast<f64>(stats.SegmentsWhole));
                    }
                    if (stats.VirtualShadowMapActive)
                    {
                        ImGui::Text("Virtual Shadow Map page invalidations: %u", stats.VirtualShadowInvalidations);
                        // Beside the layer draws above (#1592): zero draws with
                        // lamps served is a coat no lamp's face reaches -- or a
                        // lamp that reaches it and drew none of it.
                        ImGui::Text("Lamps served by the Virtual Shadow Map's local-light layers: %u",
                                    stats.VirtualShadowLocalLights);
                    }
                    // THE ZERO THAT MATTERS. Which directional technique owns
                    // the sun this frame decides which of the two counters is
                    // allowed to be zero; the other being zero is a hole.
                    const bool directionalDrawn =
                        stats.VirtualShadowMapActive ? stats.VirtualShadowLevelDraws > 0u : stats.CascadeDraws > 0u;
                    if (stats.GroomsCasting > 0u && !directionalDrawn)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.3f, 1.0f));
                        ImGui::TextWrapped("%u groom(s) are casters and the frame's directional technique (%s) "
                                           "drew none of them. Either every cascade culled the coat, or the "
                                           "family is not wired into that technique.",
                                           stats.GroomsCasting,
                                           stats.VirtualShadowMapActive ? "Virtual Shadow Map" : "CSM cascades");
                        ImGui::PopStyleColor();
                    }
                }
            }
            else
            {
                ImGui::TextDisabled("The groom pass has not run yet.");
            } });

        DrawComponent<GroomLodComponent>("Groom LOD", entity, [entity](auto& component)
                                         {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is no coat to scale. Add a "
                                   "Groom first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }

            // WHETHER THE COOK PRODUCED A CARD LEVEL is the first thing to
            // show, because it is the difference between "LOD is off" and "LOD
            // is on and can never leave the strand tier" -- and those two look
            // identical from the viewport.
            const AssetHandle groomHandle = entity.GetComponent<GroomComponent>().m_Groom;
            if (auto groom = groomHandle != 0 ? AssetManager::GetAsset<GroomAsset>(groomHandle) : nullptr)
            {
                const GroomLodLevel* cards = groom->FindLodLevel(GroomRepresentation::Card);
                if (cards == nullptr)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("This groom carries no cooked card level, so it can never leave the "
                                       "strand tier however these thresholds are set. Re-import the groom to "
                                       "cook one.");
                    ImGui::PopStyleColor();
                }
                else
                {
                    ImGui::Text("Cooked cards: %u (from %u strands), cooked for %.0f px, %.2f MiB",
                                cards->GetCurveCount(), groom->GetCurveCount(),
                                static_cast<double>(cards->SourcePixelSize),
                                static_cast<double>(cards->GetCpuMemoryBytes()) / (1024.0 * 1024.0));
                }
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off draws every strand the static budget affords at every distance -- the\n"
                                  "behaviour before this feature, and the A/B control its evidence is\n"
                                  "measured against. Turning it off also RESETS the hysteresis, so the\n"
                                  "control is the same picture every time rather than whichever tier the\n"
                                  "camera last left behind.");
            }

            ImGui::SeparatorText("Representation thresholds");
            // The global detail bias (#1616) divides every threshold below.
            // Shown here because a coat handing over at the "wrong" size under
            // a Low or Ultra preset is otherwise a mystery from this panel.
            if (const f32 bias = SanitizeGroomDetailBias(Renderer3D::GetRendererSettings().GroomDetailBias);
                !Math::BitwiseEqual(bias, 1.0f))
            {
                ImGui::TextDisabled("Quality preset's groom detail bias %.2f: cards below %.0f px in effect",
                                    static_cast<double>(bias),
                                    static_cast<double>(ApplyGroomDetailBias(component.m_CardPixelSize, bias)));
            }
            ImGui::DragFloat("Cards below (px)", &component.m_CardPixelSize, 1.0f, 0.5f, 16384.0f, "%.0f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Apparent coat height, in pixels, below which the cooked card level is\n"
                                  "drawn instead of the strands. A card is one ribbon per tuft carrying its\n"
                                  "members' summed width, so it covers the same area -- and it goes through\n"
                                  "the same shader, so the colour and the highlight do not change.");
            }
            ImGui::DragFloat("Shell below (px)", &component.m_MeshPixelSize, 1.0f, 0.5f, 16384.0f, "%.0f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Where the shell tier WOULD be selected. This engine does not ship one:\n"
                                  "the measured comparison found no reference coat saturates its own\n"
                                  "footprint at any plausible distance, so a shell would replace a\n"
                                  "see-through coat with a solid lump. A coat below this is drawn on cards\n"
                                  "and says so in Live, by name.");
            }

            ImGui::SeparatorText("Anti-thrash");
            ImGui::DragFloat("Hysteresis", &component.m_Hysteresis, 0.005f, 0.0f, 0.5f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("The hand-over edge slides by this fraction to HOLD whatever tier the coat\n"
                                  "has, so the window a transition can happen in is twice this wide. A\n"
                                  "camera whose travel is narrower than that window changes the coat's\n"
                                  "representation at most once, ever.");
            }
            {
                int holdFrames = static_cast<int>(component.m_HoldFrames);
                if (ImGui::DragInt("Hold frames", &holdFrames, 1.0f, 0, 600))
                {
                    component.m_HoldFrames = static_cast<u32>(std::clamp(holdFrames, 0, 600));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Consecutive frames a COARSER request must persist before it is taken.\n"
                                      "Refining is immediate -- a coarse coat up close is a picture anyone\n"
                                      "can see, while a fine one at distance is merely expensive. A camera\n"
                                      "that alternates every frame never accumulates this run, so it never\n"
                                      "coarsens at all.");
                }
            }

            ImGui::SeparatorText("Budgets (these scale INDEPENDENTLY)");
            {
                const auto steps = [](const char* label, u32& value, const char* tip)
                {
                    int v = static_cast<int>(value);
                    if (ImGui::DragInt(label, &v, 1.0f, 0, 16))
                    {
                        value = static_cast<u32>(std::clamp(v, 0, 16));
                    }
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", tip);
                    }
                };

                ImGui::DragFloat("Visibility full at (px)", &component.m_VisibilityFullPixelSize, 1.0f, 1.0f,
                                 16384.0f, "%.0f");
                steps("Visibility halvings", component.m_VisibilitySteps,
                      "How far the STRAND COUNT may halve. The survivors are widened by exactly the\n"
                      "factor that keeps the coat's apparent density constant, so a step down is a\n"
                      "change in where the strands are, not in how much coat there is.");

                ImGui::DragFloat("Simulation full at (px)", &component.m_SimulationFullPixelSize, 1.0f, 1.0f,
                                 16384.0f, "%.0f");
                steps("Simulation halvings", component.m_SimulationSteps,
                      "How far the SIMULATED GUIDE COUNT may halve. Its own curve, authored to start\n"
                      "earlier than visibility by default: a coat whose guides thin out looks\n"
                      "unchanged until it moves, while one whose strands thin out is visible\n"
                      "standing still.");

                ImGui::DragFloat("Shadow full at (px)", &component.m_ShadowFullPixelSize, 1.0f, 1.0f, 16384.0f,
                                 "%.0f");
                steps("Shadow halvings", component.m_ShadowSteps,
                      "How far this BIASES the coat shadow's own LOD, which spends a resolution\n"
                      "rather than a count. Added to Groom Coat Shadow's answer, never replacing it,\n"
                      "so the two stay separately authorable.");
            }

            ImGui::SeparatorText("Coverage compensation");
            ImGui::DragFloat("Max width x", &component.m_MaxWidthCompensation, 0.05f, 1.0f, 32.0f, "%.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Cap on how much a surviving strand may be widened to stand in for the\n"
                                  "ones the budget removed. The factor is 1/k -- LINEAR -- because a strand\n"
                                  "is a band whose covered area is length x width, not a sprite whose area\n"
                                  "goes as the square of its size. Past about 8x a strand reads as a flat\n"
                                  "band rather than a fibre, and beyond the cap the coat genuinely thins.");
            }

            // ── What the renderer ACTUALLY did ──────────────────────────
            //
            // The knobs above are a request; these lines are the answer. This
            // is the half of "inspectable" that matters for a LOD: a coat on
            // the wrong tier looks like a coat, and only a counter can say
            // which tier it is on and why.
            ImGui::SeparatorText("Live");
            if (const GroomRenderPass* pass = Renderer3D::GetGroomRenderPass())
            {
                const GroomLodStats& stats = pass->GetStats().Lod;
                ImGui::Text("Grooms on the selected tier: %u   held or refused: %u", stats.GroomsOnSelectedTier,
                            stats.GroomsFellBack);
                for (u32 tier = 0; tier < GroomRepresentationCount; ++tier)
                {
                    if (stats.ByRepresentation[tier] == 0u)
                    {
                        continue;
                    }
                    ImGui::Text("  %-7s %u groom(s), %u strands, %.2f MiB",
                                ToString(static_cast<GroomRepresentation>(tier)).data(),
                                stats.ByRepresentation[tier], stats.StrandsByRepresentation[tier],
                                static_cast<double>(stats.BytesByRepresentation[tier]) / (1024.0 * 1024.0));
                }
                // A number that stays at the groom count IS thrashing, reported
                // before anyone has to see it. A steady camera scores 0.
                ImGui::Text("Representation changes this frame: %u", stats.RepresentationChanges);
                // #1612: coats drawing both sides of a hand-over, and hand-overs
                // that hard-switched because the cross-fade budget was spent.
                ImGui::Text("Cross-fading: %u   hard-switched (budget spent): %u", stats.CrossFading,
                            stats.CrossFadesRefused);
                ImGui::Text("Widest compensation applied: %.2fx   grooms at the cap: %u",
                            static_cast<double>(stats.MaxWidthCompensation), stats.GroomsAtCompensationCap);

                const GroomLodFallbackReason reason = stats.DominantFallbackReason();
                if (reason != GroomLodFallbackReason::None)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("%s", ToString(reason).data());
                    ImGui::PopStyleColor();
                }
            }
            else
            {
                ImGui::TextDisabled("The groom pass has not run yet.");
            } });

        DrawComponent<GroomBindingComponent>("Groom Binding", entity, [this, entity](auto& component)
                                             {
            if (!entity.HasComponent<GroomComponent>())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("This entity has no Groom component, so there is nothing to bind. Add a Groom "
                                   "first, or remove this component.");
                ImGui::PopStyleColor();
                return;
            }

            const std::string bindingLabel =
                component.m_Binding != 0
                    ? "Binding: " + std::to_string(static_cast<u64>(component.m_Binding))
                    : "Binding: <none - build one below, or drag a .ologroombinding here>";
            ImGui::Button(bindingLabel.c_str(), ImVec2(-1.0f, 0.0f));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                    {
                        AssetHandle handle = assetManager->ImportAsset(assetPath);
                        if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::GroomBinding)
                        {
                            component.m_Binding = handle;
                        }
                        else if (handle != 0)
                        {
                            OLO_WARN("Drag-dropped asset is not a GroomBinding (type: {0})",
                                     AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::Checkbox("Enabled##GroomBinding", &component.m_Enabled);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Off leaves the coat at its BIND POSE while the body animates. That is the A/B "
                                  "control every capture of this feature is measured against, not a performance "
                                  "switch.");
            }
            ImGui::Checkbox("Show Binding Preview", &component.m_ShowBindingPreview);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Marks every bound root on the DEFORMED surface with its frame. The only view in "
                                  "which a root attached to the wrong triangle is visible before it moves.");
            }
            ImGui::DragFloat("Teleport Distance", &component.m_TeleportDistance, 0.1f, 0.01f, 10000.0f, "%.2f m");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("How far the BODY may jump in one frame before the previous-frame strand "
                                  "positions are thrown away. Too low costs a frame of motion blur during fast "
                                  "motion; too high smears the whole coat across the screen on a cut.");
            }

            // ── The target body ────────────────────────────────
            ImGui::SeparatorText("Target body");
            Entity targetEntity = component.m_TargetEntity != 0 && m_Context
                                      ? m_Context->GetEntityByUUID(component.m_TargetEntity)
                                      : entity;
            {
                const std::string targetLabel =
                    component.m_TargetEntity == 0
                        ? std::string("Target: <this entity's own mesh>")
                        : (targetEntity ? "Target: " + targetEntity.GetName()
                                        : "Target: <missing entity " +
                                              std::to_string(static_cast<u64>(component.m_TargetEntity)) + ">");
                ImGui::Button(targetLabel.c_str(), ImVec2(-1.0f, 0.0f));
                if (ImGui::BeginDragDropTarget())
                {
                    // The hierarchy's own drag payload, so a body is chosen by
                    // dragging it out of the tree rather than by typing a UUID.
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_REPARENT"))
                    {
                        if (payload->DataSize == static_cast<int>(sizeof(UUID)))
                        {
                            component.m_TargetEntity = *static_cast<const UUID*>(payload->Data);
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("The entity carrying the body this coat grows on. Drag one from the scene "
                                      "hierarchy. Empty means this entity's own mesh, which is the usual case for "
                                      "a groom parented under its character.");
                }
                if (component.m_TargetEntity != 0 && ImGui::Button("Clear Target"))
                {
                    component.m_TargetEntity = 0;
                }
            }

            // ── What the binding holds, and whether it still fits ────────
            if (component.m_Binding != 0)
            {
                if (Ref<GroomBindingAsset> const binding =
                        AssetManager::GetAsset<GroomBindingAsset>(component.m_Binding))
                {
                    ImGui::SeparatorText("Contents");
                    ImGui::Text("Roots: %u   Binder v%u", binding->GetRootCount(), binding->GetBinderVersion());
                    ImGui::Text("Exact: %u   Clamped: %u   Distant: %u",
                                binding->GetQualityCount(GroomRootBindQuality::Exact),
                                binding->GetQualityCount(GroomRootBindQuality::Clamped),
                                binding->GetQualityCount(GroomRootBindQuality::Distant));
                    ImGui::Text("Max rest distance: %.4f", binding->GetMaxRestDistance());
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("How far the furthest root sits from the surface it is bound to, in "
                                          "object-space units. A coat bound to the WRONG body misses by metres; "
                                          "a coat authored with a shell offset misses by millimetres.");
                    }
                    ImGui::TextWrapped("Groom source: %s", binding->GetGroomSourcePath().empty()
                                                               ? "<unrecorded>"
                                                               : binding->GetGroomSourcePath().c_str());
                    ImGui::TextWrapped("Target source: %s", binding->GetTargetSourcePath().empty()
                                                                ? "<unrecorded>"
                                                                : binding->GetTargetSourcePath().c_str());

                    // THE CHECK, run live against what is actually in the scene.
                    // This is the whole point of the panel: a binding that will
                    // be refused at render time says so here, by name, while the
                    // character is standing still.
                    const auto& groomComponent = entity.GetComponent<GroomComponent>();
                    if (Ref<GroomAsset> const groom = AssetManager::GetAsset<GroomAsset>(groomComponent.m_Groom))
                    {
                        GroomBindingRejectReason reason = GroomBindingRejectReason::NoTarget;
                        if (const auto target = GroomAuthoring::ResolveTarget(targetEntity); target)
                        {
                            const GroomSurfaceView view =
                                GroomAuthoring::MakeSurfaceView(*target.m_Surface, target.m_Skeleton);
                            reason = view.IsUsable()
                                         ? binding->CheckCompatibility(GroomBindingBuilder::SignGroom(*groom),
                                                                       GroomBindingBuilder::SignTarget(view))
                                         : GroomBindingRejectReason::TargetNotReady;
                        }

                        ImGui::SeparatorText("Compatibility");
                        if (reason == GroomBindingRejectReason::None)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.9f, 0.4f, 1.0f));
                            ImGui::TextWrapped("Attaches: this binding matches the groom and the body in front of "
                                               "it.");
                            ImGui::PopStyleColor();
                        }
                        else
                        {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                            ImGui::TextWrapped("Refused (%s): %s", std::string(ToString(reason)).c_str(),
                                               std::string(DescribeGroomBindingReject(reason)).c_str());
                            ImGui::PopStyleColor();
                        }
                    }
                }
                else
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                    ImGui::TextWrapped("The referenced binding asset did not load - see OloEngine.log for the "
                                       "reason the .ologroombinding was rejected.");
                    ImGui::PopStyleColor();
                }
            }

            // ── Building one ──────────────────────────────────
            ImGui::SeparatorText("Build");
            ImGui::DragFloat("Search Radius", &m_GroomBindSearchRadius, 0.01f, 0.001f, 1000.0f, "%.3f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Roots further than this from the surface are still bound - dropping them would "
                                  "leave a bald patch - but are counted as Distant so a groom on the wrong body is "
                                  "a number rather than a look.");
            }

            const bool canBuild = m_Context != nullptr && !m_Context->IsRunning();
            if (!canBuild)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.7f, 0.2f, 1.0f));
                ImGui::TextWrapped("Stop Play mode to build a binding. A binding records the body's BIND POSE, and "
                                   "building it from an animated pose produces one that is correct for that frame "
                                   "and wrong for every other - which nothing downstream can detect.");
                ImGui::PopStyleColor();
            }
            ImGui::BeginDisabled(!canBuild);
            if (ImGui::Button("Build Binding", ImVec2(-1.0f, 0.0f)))
            {
                BuildGroomBinding(entity, component);
            }
            ImGui::EndDisabled(); });

        DrawComponent<FluidComponent>("Fluid", entity, [](auto& component)
                                      {
                ImGui::Checkbox("Enabled##Fluid", &component.m_Enabled);

                ImGui::SeparatorText("Domain");
                ImGui::DragFloat3("Half Extents##Fluid", glm::value_ptr(component.m_DomainHalfExtents), 0.1f, 0.25f, 256.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Axis-aligned simulation box centred on the entity's world position (entity rotation is ignored).");

                int maxParticles = static_cast<int>(component.m_MaxParticles);
                if (ImGui::DragInt("Max Particles", &maxParticles, 256.0f, 64, 1000000))
                    component.m_MaxParticles = static_cast<u32>(std::max(maxParticles, 64));

                const char* modeNames[] = { "Auto", "GPU", "CPU" };
                if (int mode = static_cast<int>(component.m_SolverMode); ImGui::Combo("Solver##Fluid", &mode, modeNames, IM_ARRAYSIZE(modeNames)))
                    component.m_SolverMode = static_cast<FluidSolverMode>(mode);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Auto: GPU when a renderer exists, CPU when headless. CPU is the deterministic reference solver (also forced by OLO_FLUID_SEQUENTIAL=1).");

                ImGui::DragFloat("Prefill Fraction", &component.m_PrefillFraction, 0.01f, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Fill this fraction of the domain height with resting fluid at simulation start (dam-break / pool).");

                ImGui::SeparatorText("Settings");
                const std::string fluidSettingsLabel = component.m_Settings != 0
                    ? "Settings: " + std::to_string(static_cast<u64>(component.m_Settings))
                    : "Settings: <engine defaults — drag a .olofluid here>";
                ImGui::Button(fluidSettingsLabel.c_str(), ImVec2(-1.0f, 0.0f));
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                    {
                        std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                        if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                        {
                            AssetHandle handle = assetManager->ImportAsset(assetPath);
                            if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::FluidSettings)
                            {
                                component.m_Settings = handle;
                            }
                            else if (handle != 0)
                            {
                                OLO_WARN("Drag-dropped asset is not a FluidSettings (type: {0})",
                                         AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (component.m_Settings != 0)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear##FluidSettings"))
                        component.m_Settings = 0;
                } });

        DrawComponent<FluidEmitterComponent>("Fluid Emitter", entity, [](auto& component)
                                             {
                ImGui::Checkbox("Enabled##FluidEmitter", &component.m_Enabled);
                ImGui::DragFloat("Rate", &component.m_Rate, 10.0f, 0.0f, 200000.0f, "%.0f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Particles per second, emitted along the entity's forward (-Z) axis into the fluid domain that contains the emitter.");
                ImGui::DragFloat("Speed", &component.m_Speed, 0.1f, 0.0f, 100.0f, "%.1f");
                ImGui::DragFloat("Spread Radius", &component.m_SpreadRadius, 0.01f, 0.0f, 10.0f, "%.2f"); });

        DrawComponent<FluidKillVolumeComponent>("Fluid Kill Volume", entity, [](auto& component)
                                                {
                ImGui::Checkbox("Enabled##FluidKill", &component.m_Enabled);
                ImGui::DragFloat3("Half Extents##FluidKill", glm::value_ptr(component.m_HalfExtents), 0.1f, 0.01f, 256.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Fluid particles inside this axis-aligned box (centred on the entity) are deleted — drains, level exits."); });

        DrawComponent<FogVolumeComponent>("Fog Volume", entity, [](auto& component)
                                          {
                ImGui::Checkbox("Enabled##FogVolume", &component.m_Enabled);

                const char* shapeNames[] = { "Box", "Sphere", "Cylinder", "Volume (OpenVDB)" };
                if (int shape = static_cast<int>(component.m_Shape); ImGui::Combo("Shape##FogVolume", &shape, shapeNames, IM_ARRAYSIZE(shapeNames)))
                    component.m_Shape = static_cast<FogVolumeShape>(shape);

                if (component.m_Shape == FogVolumeShape::Sphere)
                {
                    ImGui::DragFloat("Radius##FogVolume", &component.m_Extents.x, 0.1f, 0.1f, 500.0f, "%.1f");
                }
                else if (component.m_Shape == FogVolumeShape::Cylinder)
                {
                    ImGui::DragFloat("Radius##FogVolCyl", &component.m_Extents.x, 0.1f, 0.1f, 500.0f, "%.1f");
                    ImGui::DragFloat("Half Height##FogVolCyl", &component.m_Extents.y, 0.1f, 0.1f, 500.0f, "%.1f");
                }
                else
                {
                    DrawVec3Control("Half Extents", component.m_Extents);
                }

                if (component.m_Shape == FogVolumeShape::Texture3D)
                {
                    ImGui::SeparatorText("Volume Asset");
                    const std::string volumeLabel = component.m_DensityVolume != 0
                        ? "Volume: " + std::to_string(static_cast<u64>(component.m_DensityVolume))
                        : "Volume: <none — drag an imported .vdb / .olovol here>";
                    ImGui::Button(volumeLabel.c_str(), ImVec2(-1.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                            if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>())
                            {
                                AssetHandle handle = assetManager->ImportAsset(assetPath);
                                if (handle != 0 && AssetManager::GetAssetType(handle) == AssetType::Volume)
                                {
                                    component.m_DensityVolume = handle;
                                    // Seed Extents from the imported grid's own
                                    // preserved dimensions/voxel size (#724) —
                                    // otherwise the user is left eyeballing the
                                    // default (5,5,5) box against a volume whose
                                    // real-world size the .vdb import already
                                    // knows exactly. Rotation/off-center
                                    // translation in the source grid's transform
                                    // is NOT applied here (Extents is a symmetric
                                    // half-size, not a full affine transform) —
                                    // a known limitation for a later pass.
                                    if (auto volumeAsset = AssetManager::GetAsset<VolumeAsset>(handle))
                                    {
                                        const glm::vec3 halfSize =
                                            glm::vec3(volumeAsset->GetDimensions()) * volumeAsset->GetVoxelSize() * 0.5f;
                                        if (halfSize.x > 0.0f && halfSize.y > 0.0f && halfSize.z > 0.0f)
                                        {
                                            component.m_Extents = halfSize;
                                        }
                                    }
                                }
                                else if (handle != 0)
                                {
                                    OLO_WARN("Drag-dropped asset is not a Volume (type: {0})",
                                             AssetUtils::AssetTypeToString(AssetManager::GetAssetType(handle)));
                                }
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (component.m_DensityVolume != 0)
                    {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Clear##FogVolumeDensityVolume"))
                            component.m_DensityVolume = 0;
                    }
                }

                ImGui::ColorEdit3("Color##FogVolume", glm::value_ptr(component.m_Color));
                ImGui::DragFloat("Density##FogVolume", &component.m_Density, 0.01f, 0.0f, 100.0f, "%.3f");
                ImGui::DragFloat("Falloff Distance##FogVolume", &component.m_FalloffDistance, 0.05f, 0.0f, 100.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Boundary fade distance in world-space units");
                ImGui::DragInt("Priority##FogVolume", &component.m_Priority, 1, -100, 100);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Higher priority volumes blend on top");
                ImGui::DragFloat("Blend Weight##FogVolume", &component.m_BlendWeight, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::Checkbox("Affect Transparent##FogVolume", &component.m_AffectTransparent); });

        DrawComponent<DecalComponent>("Decal", entity, [](auto& component)
                                      {
                ImGui::ColorEdit4("Color##Decal", glm::value_ptr(component.m_Color));
                DrawVec3Control("Size", component.m_Size);
                constexpr f32 kMinDecalAxis = 1e-3f;
                component.m_Size.x = glm::max(component.m_Size.x, kMinDecalAxis);
                component.m_Size.y = glm::max(component.m_Size.y, kMinDecalAxis);
                component.m_Size.z = glm::max(component.m_Size.z, kMinDecalAxis);
                ImGui::DragFloat("Fade Distance##Decal", &component.m_FadeDistance, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::SliderFloat("Normal Threshold##Decal", &component.m_NormalAngleThreshold, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Covers only surfaces facing the projection axis (the box's Y):\n"
                                      "the cosine between surface normal and axis must reach this.\n"
                                      "0 covers every surface; 0.5 skips surfaces turned more than 60 degrees away.");

                // Deferred G-Buffer target channel.
                static const char* kDecalModes[] = { "Albedo", "Normal", "RMA", "Emissive" };
                if (i32 currentMode = static_cast<i32>(component.m_Mode); ImGui::Combo("Mode##Decal", &currentMode, kDecalModes, IM_ARRAYSIZE(kDecalModes)))
                {
                    component.m_Mode = static_cast<DecalMode>(currentMode);
                }

                ImGui::Checkbox("Transparent##Decal", &component.m_Transparent);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Route this decal through the forward (alpha-blended /\n"
                                      "WB-OIT) pipeline instead of the deferred G-Buffer\n"
                                      "overlay. Required for decals that need to blend\n"
                                      "against the lit scene colour (glass stickers, smoke\n"
                                      "puddles). Ignored in Forward/Forward+ paths — all\n"
                                      "forward decals are already transparent overlays.");
                }

                auto drawTextureSlot = [](const char* label, Ref<Texture2D>& slot, bool srgb)
                {
                    ImGui::PushID(label);
                    ImGui::Button(label, ImVec2(100.0f, 0.0f));
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                        {
                            std::filesystem::path texturePath = PathFromUtf8Payload(*payload);
                            auto manager = Project::GetAssetManager().As<EditorAssetManager>();
                            const auto texture = manager ? manager->ImportTexture(texturePath, srgb) : nullptr;
                            if (texture && texture->IsLoaded())
                            {
                                slot = texture;
                            }
                            else
                            {
                                OLO_WARN("Could not load texture {0}", texturePath.filename().string());
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!slot);
                    if (ImGui::Button("X", ImVec2(20.0f, 0.0f)))
                        slot = nullptr;
                    ImGui::EndDisabled();
                    if (slot && ImGui::IsItemHovered())
                        ImGui::SetTooltip("Clear texture slot");
                    ImGui::PopID();
                };

                drawTextureSlot("Albedo Texture", component.m_AlbedoTexture, /*srgb=*/true);
                drawTextureSlot("Normal Texture", component.m_NormalTexture, /*srgb=*/false);
                drawTextureSlot("RMA Texture", component.m_RMATexture, /*srgb=*/false);
                drawTextureSlot("Emissive Texture", component.m_EmissiveTexture, /*srgb=*/true); });

        DrawComponent<LightProbeComponent>("Light Probe", entity, [](auto& component)
                                           {
                ImGui::DragFloat("Influence Radius", &component.m_InfluenceRadius, 0.1f, 0.1f, 100.0f, "%.1f");
                ImGui::DragFloat("Intensity##LightProbe", &component.m_Intensity, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::Checkbox("Active##LightProbe", &component.m_Active); });

        DrawComponent<LightProbeVolumeComponent>("Light Probe Volume", entity, [this](auto& component)
                                                 {
                {
                    glm::vec3 const prevMin = component.m_BoundsMin;
                    glm::vec3 const prevMax = component.m_BoundsMax;
                    DrawVec3Control("Bounds Min", component.m_BoundsMin);
                    DrawVec3Control("Bounds Max", component.m_BoundsMax);
                    if (component.m_BoundsMin != prevMin || component.m_BoundsMax != prevMax)
                    {
                        component.m_Dirty = true;
                    }
                }
                if (i32 res[3] = { component.m_Resolution.x, component.m_Resolution.y, component.m_Resolution.z }; ImGui::DragInt3("Resolution", res, 1, 1, 64))
                {
                    component.m_Resolution = glm::ivec3(res[0], res[1], res[2]);
                    component.m_Dirty = true;
                }
                if (ImGui::DragFloat("Spacing", &component.m_Spacing, 0.1f, 0.1f, 50.0f, "%.1f"))
                {
                    component.m_Dirty = true;
                }
                if (ImGui::DragFloat("Intensity##ProbeVolume", &component.m_Intensity, 0.01f, 0.0f, 10.0f, "%.2f"))
                {
                    component.m_Dirty = true;
                }
                if (ImGui::Checkbox("Active##ProbeVolume", &component.m_Active))
                {
                    component.m_Dirty = true;
                }
                ImGui::Text("Total Probes: %d", component.GetTotalProbeCount());
                ImGui::Text("Baked Data: %s", component.m_BakedDataAsset != 0 ? "Yes" : "No");
                ImGui::Checkbox("Show Debug Probes", &component.m_ShowDebugProbes);

                ImGui::Separator();

                // Realtime DDGI controls (issue #632)
                const char* modeItems[] = { "Baked", "Realtime", "Hybrid" };
                if (int modeIdx = static_cast<int>(component.m_Mode); ImGui::Combo("Mode##ProbeVolume", &modeIdx, modeItems, IM_ARRAYSIZE(modeItems)))
                {
                    component.m_Mode = static_cast<LightProbeVolumeComponent::Mode>(modeIdx);
                    component.m_Dirty = true;
                }
                if (component.m_Mode != LightProbeVolumeComponent::Mode::Baked)
                {
                    // Rays per probe snaps to the octahedral cache resolutions (8x8 / 16x16 / 32x32).
                    const i32 kRaySteps[] = { 64, 256, 1024 };
                    int rayIdx = IM_ARRAYSIZE(kRaySteps) - 1;
                    for (int i = 0; i < IM_ARRAYSIZE(kRaySteps); ++i)
                    {
                        if (component.m_RaysPerProbe <= kRaySteps[i]) { rayIdx = i; break; }
                    }
                    if (ImGui::Combo("Rays Per Probe", &rayIdx, "64\0""256\0""1024\0\0"))
                    {
                        component.m_RaysPerProbe = kRaySteps[rayIdx];
                        component.m_Dirty = true;
                    }
                    if (ImGui::DragFloat("Hysteresis", &component.m_Hysteresis, 0.005f, 0.0f, 0.98f, "%.3f"))
                    {
                        component.m_Dirty = true;
                    }
                    if (ImGui::DragInt("Capture Budget", &component.m_ProbeCaptureBudget, 1, 1, 64))
                    {
                        component.m_Dirty = true;
                    }
                    if (ImGui::DragInt("Relight Budget", &component.m_RelightBudget, 1, 0, 4096))
                    {
                        component.m_Dirty = true;
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("(0 = all)");
                    if (ImGui::DragFloat("Self Shadow Bias", &component.m_SelfShadowBias, 0.01f, 0.0f, 1.0f, "%.2f"))
                    {
                        component.m_Dirty = true;
                    }

                    // Bounce coverage (issue #751). A volume fitted to a
                    // room's AIR excludes every wall, floor and ceiling — i.e.
                    // every surface the infinite-bounce term gathers from —
                    // and used to kill that term outright with no visual
                    // signature beyond "the GI looks a bit dim". The bounce
                    // gather now reaches one probe spacing past the bounds,
                    // which covers the natural authoring; this readout is what
                    // catches the volumes it does NOT cover.
                    //
                    // Gated on m_Active and on the pass having run this frame:
                    // the pass is a process-wide singleton and the engine
                    // submits ONE volume at a time (ADR 0007), so an inactive
                    // component would otherwise display — and be warned about
                    // for — a different volume's coverage.
                    const DDGIProbeUpdatePass* ddgi = Renderer3D::GetDDGIPass();
                    f32 const coverage = (ddgi != nullptr && component.m_Active && ddgi->RanThisFrame())
                                             ? ddgi->GetBounceCoverage()
                                             : -1.0f;
                    if (coverage >= 0.0f) // < 0 = nothing captured to measure yet
                    {
                        if (coverage < 0.5f)
                        {
                            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.15f, 1.0f), "Bounce coverage: %.0f%%",
                                               static_cast<f64>(coverage) * 100.0);
                            if (ImGui::IsItemHovered())
                            {
                                ImGui::SetTooltip(
                                    "Most of the surfaces these probes see fall outside the volume, so they "
                                    "contribute little or no bounce light.\n\n"
                                    "Grow the bounds to ENCLOSE the walls, floor and ceiling you want bounce "
                                    "light from — not just the space the camera moves through. The bounce "
                                    "gather already reaches one probe spacing past the bounds.");
                            }
                        }
                        else
                        {
                            ImGui::TextDisabled("Bounce coverage: %.0f%%", static_cast<f64>(coverage) * 100.0);
                        }
                    }
                }

                ImGui::Separator();

                // Bake progress state (static per-frame tracking)
                static f32 s_BakeProgress = 0.0f;
                static bool s_BakeInProgress = false;

                // Realtime mode never reads the baked SH asset, so hide the bake
                // UI there; Baked and Hybrid both consume it.
                if (component.m_Mode != LightProbeVolumeComponent::Mode::Realtime)
                {
                    if (s_BakeInProgress)
                    {
                        ImGui::ProgressBar(s_BakeProgress, ImVec2(-1.0f, 0.0f), "Baking...");
                    }

                    if (ImGui::Button("Bake Light Probes"))
                    {
                        OLO_PROFILE_SCOPE("Bake Light Probes");
                        s_BakeInProgress = true;
                        s_BakeProgress = 0.0f;
                        auto asset = Ref<LightProbeVolumeAsset>::Create();
                        LightProbeBaker::BakeVolume(
                            m_Context,
                            component,
                            asset,
                            64,
                            [](u32 current, u32 total)
                            {
                                s_BakeProgress = static_cast<f32>(current) / static_cast<f32>(total);
                                OLO_CORE_INFO("Baking probe {}/{}", current, total);
                            });
                        s_BakeInProgress = false;
                        s_BakeProgress = 1.0f;

                        // Register the baked asset and assign its handle to the component
                        AssetHandle handle = AssetManager::AddMemoryOnlyAsset(asset);
                        component.m_BakedDataAsset = handle;
                        component.m_Dirty = true;
                        OLO_CORE_INFO("Light probe baking complete ({} probes), asset handle: {}", component.GetTotalProbeCount(), handle);
                    }

                    // Path-traced bake (issue #439): same probe grid, same SH
                    // storage convention, but the incident radiance comes from
                    // the CPU reference path tracer over the lightmap-static
                    // geometry set — no GL capture, full multi-bounce GI, so
                    // dynamic objects sample ground-truth-quality probes.
                    if (ImGui::Button("Bake Light Probes (Path Traced)"))
                    {
                        OLO_PROFILE_SCOPE("Bake Light Probes (Path Traced)");
                        s_BakeInProgress = true;
                        s_BakeProgress = 0.0f;

                        // The SAME static set the scene lightmap bakes
                        // (EditorLayer::BakeLightmaps): the shared receiver
                        // gather, which since issue #867 covers instanced and
                        // model receivers as well as MeshComponent. Going
                        // through it rather than re-writing the predicate is
                        // the point — a probe bake tracing a different world
                        // than the lightmap bake would disagree with it
                        // photometrically for no visible reason.
                        PathTracing::ReferenceSceneBuilder builder;
                        const auto receivers = GatherLightmapReceivers(*m_Context);
                        builder.AddLightmapReceivers(*m_Context, { receivers.GetData(), static_cast<sizet>(receivers.Num()) });

                        bool baked = false;
                        auto asset = Ref<LightProbeVolumeAsset>::Create();
                        if (builder.GetPendingGeometryCount() == 0)
                        {
                            // Same bail as the lightmap bake: proceeding would
                            // overwrite a possibly good bake with an all-dark,
                            // all-invalid one.
                            OLO_CORE_WARN("Path-traced probe bake: no entities are marked Lightmap Static — nothing to bake");
                        }
                        else
                        {
                            // The same richer population the lightmap bake
                            // takes (issue #869, ADR 0022) — and it must be
                            // the same, or the two bake buttons disagree
                            // photometrically for no visible reason, which is
                            // the whole point of sharing the receiver gather.
                            PathTracing::ReferenceTextureCaptor captor;
                            const PathTracing::CapturedSky sky = PathTracing::CaptureSceneSky(*m_Context);
                            PathTracing::ReferenceSceneBuildOptions buildOptions;
                            buildOptions.MaterialMapProvider = captor.MakeMaterialMapProvider();
                            buildOptions.EnvironmentCubemap = sky.Cubemap;
                            buildOptions.EnvironmentIntensity = sky.Intensity;
                            PathTracing::ReferenceScene const world = builder.Build(buildOptions);
                            OLO_CORE_INFO("Path-traced probe bake reference world: {} material texture(s) "
                                          "captured, {} unreadable, sky {}",
                                          captor.GetStats().Captured, captor.GetStats().Failed,
                                          sky.Cubemap ? "captured" : "absent");
                            LightProbePathTracedBakeSettings const bakeSettings{};
                            baked = LightProbeBaker::BakeVolumePathTraced(
                                world,
                                component,
                                asset,
                                bakeSettings,
                                [](i32 current, i32 total)
                                {
                                    s_BakeProgress = static_cast<f32>(current) / static_cast<f32>(total);
                                    OLO_CORE_INFO("Baking probe (path traced) {}/{}", current, total);
                                });
                        }
                        s_BakeInProgress = false;
                        s_BakeProgress = 1.0f;

                        if (baked)
                        {
                            // Store the result THE SAME WAY the cubemap button
                            // above does, so the two bake modes stay symmetric.
                            // TODO(#439): persist to a real asset file — a
                            // memory-only asset does not survive an editor
                            // restart or scene reload (same weakness as the
                            // cubemap route; fix both together).
                            AssetHandle handle = AssetManager::AddMemoryOnlyAsset(asset);
                            component.m_BakedDataAsset = handle;
                            component.m_Dirty = true;
                            OLO_CORE_INFO("Path-traced light probe bake complete ({} probes), asset handle: {}", component.GetTotalProbeCount(), handle);
                        }
                        else
                        {
                            s_BakeProgress = 0.0f;
                            OLO_CORE_ERROR("Path-traced light probe bake failed — see log above");
                        }
                    }
                    if (s_BakeProgress > 0.0f && !s_BakeInProgress)
                    {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.2f, 0.8f, 0.2f, 1.0f), "Complete!");
                    }
                } });

        DrawComponent<ReflectionProbeComponent>("Reflection Probe", entity, [this, entity](auto& component)
                                                {
            if (ImGui::DragFloat("Influence Radius", &component.m_InfluenceRadius, 0.1f, 0.1f, 1000.0f, "%.2f"))
            {
                component.m_NeedsBake = true;
            }
            ImGui::DragFloat("Blend Distance", &component.m_BlendDistance, 0.05f, 0.0f, 100.0f, "%.2f");
            ImGui::DragFloat("Intensity##ReflectionProbe", &component.m_Intensity, 0.01f, 0.0f, 10.0f, "%.2f");
            if (i32 resolution = static_cast<i32>(component.m_Resolution); ImGui::SliderInt("Resolution##ReflectionProbe", &resolution, 16, 1024))
            {
                component.m_Resolution = static_cast<u32>(std::clamp(resolution, 16, 2048));
                component.m_NeedsBake = true;
            }
            ImGui::Checkbox("Active##ReflectionProbe", &component.m_Active);

            ImGui::Separator();

            bool const hasBake = component.m_BakedEnvironment && component.m_BakedEnvironment->HasIBL();
            ImGui::Text("Baked: %s", hasBake ? "Yes" : "No");
            if (component.m_NeedsBake && hasBake)
            {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "(stale)");
            }

            if (ImGui::Button("Bake Reflection Probe"))
            {
                OLO_PROFILE_SCOPE("Bake Reflection Probe");
                glm::vec3 position(0.0f);
                if (entity.template HasComponent<TransformComponent>())
                {
                    position = m_Context->ComputeWorldPosition(entity);
                }
                bool const ok = ReflectionProbeBaker::BakeProbe(m_Context, position, component);
                if (ok)
                {
                    OLO_CORE_INFO("Reflection probe baked at ({}, {}, {})", position.x, position.y, position.z);
                }
                else
                {
                    OLO_CORE_ERROR("Reflection probe bake failed");
                }
            } });

        DrawComponent<StreamingVolumeComponent>("Streaming Volume", entity, [](auto& component)
                                                {
            // Region assignment: show current handle and browse button
            ImGui::Text("Region ID: %llu", static_cast<unsigned long long>(static_cast<u64>(component.RegionAssetHandle)));

            if (ImGui::Button("Browse Region File..."))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "Streaming Region (*.oloregion)\0*.oloregion\0");
                if (!filepath.empty())
                {
                    // Parse the .oloregion header to extract RegionID
                    auto data = StreamingRegionSerializer::ParseRegionFile(filepath);
                    if (data && data["RegionID"])
                    {
                        component.RegionAssetHandle = data["RegionID"].as<u64>(0);
                    }
                }
            }

            // Drag-drop from ContentBrowser
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_REGION"))
                {
                    std::filesystem::path regionPath = PathFromUtf8Payload(*payload);
                    auto data = StreamingRegionSerializer::ParseRegionFile(regionPath);
                    if (data && data["RegionID"])
                    {
                        component.RegionAssetHandle = data["RegionID"].as<u64>(0);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // Activation mode combo
            const char* modeNames[] = { "Proximity", "Manual" };
            if (int currentMode = static_cast<int>(component.ActivationMode); ImGui::Combo("Activation Mode", &currentMode, modeNames, IM_ARRAYSIZE(modeNames)))
            {
                component.ActivationMode = static_cast<StreamingActivationMode>(currentMode);
            }

            ImGui::DragFloat("Load Radius", &component.LoadRadius, 1.0f, 10.0f, 10000.0f);
            ImGui::DragFloat("Unload Radius", &component.UnloadRadius, 1.0f, 10.0f, 10000.0f);

            if (component.UnloadRadius < component.LoadRadius)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.0f, 1.0f),
                    "Warning: Unload < Load radius causes thrashing");
            }

            ImGui::Text("Loaded: %s", component.IsLoaded ? "Yes" : "No"); });

        DrawComponent<NetworkIdentityComponent>("Network Identity", entity, [](auto& component)
                                                {
            ImGui::DragScalar("Owner Client ID", ImGuiDataType_U32, &component.OwnerClientID);

            const char* authorityStrings[] = { "Server", "Client", "Shared" };
            if (int currentAuthority = static_cast<int>(component.Authority); ImGui::Combo("Authority", &currentAuthority, authorityStrings, IM_ARRAYSIZE(authorityStrings)))
            {
                component.Authority = static_cast<ENetworkAuthority>(currentAuthority);
            }

            ImGui::Checkbox("Is Replicated", &component.IsReplicated); });

        DrawComponent<VisualScriptComponent>("Visual Script", entity, [](auto& component)
                                             {
            // Graph asset picker.
            if (component.m_Graph != 0)
            {
                auto metadata = AssetManager::GetAssetMetadata(component.m_Graph);
                if (metadata.IsValid())
                    ImGui::Text("Graph: %s", metadata.FilePath.filename().string().c_str());
                else
                    ImGui::TextColored(ImVec4(0.95f, 0.4f, 0.4f, 1.0f), "Graph: <invalid handle>");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "No graph assigned");
            }

            if (ImGui::Button("Browse...##VisualScriptAsset"))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "Visual Script (*.olovs)\0*.olovs\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>(); assetManager)
                    {
                        if (AssetHandle importedHandle = assetManager->ImportAsset(filepath); importedHandle != 0)
                        {
                            auto metadata = AssetManager::GetAssetMetadata(importedHandle);
                            if (metadata.Type == AssetType::VisualScript)
                                component.m_Graph = importedHandle;
                            else
                                OLO_CORE_WARN("Imported asset is not a VisualScript");
                        }
                    }
                }
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (assetPath.extension() == ".olovs")
                    {
                        if (auto assetManager = Project::GetAssetManager().As<EditorAssetManager>(); assetManager)
                        {
                            if (AssetHandle importedHandle = assetManager->ImportAsset(assetPath); importedHandle != 0)
                                component.m_Graph = importedHandle;
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (component.m_Graph != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##VisualScriptAsset"))
                    component.m_Graph = 0;
            }

            ImGui::Checkbox("Enabled", &component.m_Enabled);

            // ── Per-entity variable overrides ─────────────────────────────────
            // Driven by the ASSET's declared variables, not by whatever keys the
            // override map happens to hold: a free-form key/value editor would
            // let anyone type a name no graph reads, and the runtime only warns
            // about that once.
            ImGui::SeparatorText("Variable overrides");
            auto graphAsset = component.m_Graph != 0
                                  ? AssetManager::GetAsset<OloEngine::VisualScript::VisualScriptAsset>(component.m_Graph)
                                  : nullptr;
            if (!graphAsset)
            {
                ImGui::TextDisabled("Assign a graph to override its variables.");
                // Overrides already on the component outlive the graph reference —
                // clearing the handle, or deleting the asset, must not hide them.
                DrawVisualScriptStaleOverrides(component, nullptr);
            }
            else if (graphAsset->m_Variables.empty())
            {
                ImGui::TextDisabled("This graph declares no variables.");
                DrawVisualScriptStaleOverrides(component, graphAsset.Raw());
            }
            else
            {
                for (const auto& variable : graphAsset->m_Variables)
                {
                    ImGui::PushID(variable.m_Name.c_str());
                    auto it = component.m_VariableOverrides.find(variable.m_Name);
                    bool overridden = it != component.m_VariableOverrides.end();

                    if (ImGui::Checkbox("##override", &overridden))
                    {
                        if (overridden)
                            component.m_VariableOverrides.insert_or_assign(variable.m_Name, variable.m_DefaultValue);
                        else
                            component.m_VariableOverrides.erase(variable.m_Name);
                    }
                    ImGui::SameLine();
                    ImGui::Text("%s (%s)", variable.m_Name.c_str(),
                                OloEngine::VisualScript::PinTypeToString(variable.m_Type));

                    if (auto entry = component.m_VariableOverrides.find(variable.m_Name);
                        entry != component.m_VariableOverrides.end())
                    {
                        ImGui::Indent();
                        DrawVisualScriptOverride(entry->second, variable.m_Type);
                        ImGui::Unindent();
                    }
                    ImGui::PopID();
                }

                DrawVisualScriptStaleOverrides(component, graphAsset.Raw());
            } });

        DrawComponent<DialogueComponent>("Dialogue", entity, [](auto& component)
                                         {
            // Asset handle display
            if (component.m_DialogueTree != 0)
            {
                auto metadata = AssetManager::GetAssetMetadata(component.m_DialogueTree);
                if (metadata.IsValid())
                    ImGui::Text("Asset: %s", metadata.FilePath.filename().string().c_str());
                else
                    ImGui::Text("Asset: <invalid handle>");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "No dialogue assigned");
            }

            // Browse button
            if (ImGui::Button("Browse...##DialogueAsset"))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "Dialogue Tree (*.olodialogue)\0*.olodialogue\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                    if (assetManager)
                    {
                        AssetHandle importedHandle = assetManager->ImportAsset(filepath);
                        if (importedHandle != 0)
                        {
                            auto metadata = AssetManager::GetAssetMetadata(importedHandle);
                            if (metadata.Type == AssetType::DialogueTree)
                                component.m_DialogueTree = importedHandle;
                            else
                                OLO_CORE_WARN("Imported asset is not a DialogueTree");
                        }
                    }
                }
            }

            if (component.m_DialogueTree != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear"))
                    component.m_DialogueTree = 0;
            }

            // Drag-drop target (also accepts drops on the Browse button)
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                {
                    std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                    if (assetPath.extension() == ".olodialogue")
                    {
                        auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                        if (assetManager)
                        {
                            AssetHandle importedHandle = assetManager->ImportAsset(assetPath);
                            if (importedHandle != 0)
                            {
                                auto metadata = AssetManager::GetAssetMetadata(importedHandle);
                                if (metadata.Type == AssetType::DialogueTree)
                                    component.m_DialogueTree = importedHandle;
                                else
                                    OLO_CORE_WARN("Dropped asset is not a DialogueTree");
                            }
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::Separator();
            ImGui::Checkbox("Auto Trigger", &component.m_AutoTrigger);
            ImGui::DragFloat("Trigger Radius", &component.m_TriggerRadius, 0.1f, 0.0f, 100.0f);
            ImGui::Checkbox("Trigger Once", &component.m_TriggerOnce);

            if (component.m_HasTriggered)
            {
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "(Already triggered)");
                ImGui::SameLine();
                if (ImGui::SmallButton("Reset"))
                    component.m_HasTriggered = false;
            } });

        DrawComponent<NavMeshBoundsComponent>("NavMesh Bounds", entity, [](auto& component)
                                              {
            ImGui::DragFloat3("Min", &component.m_Min.x, 1.0f);
            ImGui::DragFloat3("Max", &component.m_Max.x, 1.0f);
            for (int i = 0; i < 3; ++i)
            {
                if (component.m_Min[i] > component.m_Max[i])
                    std::swap(component.m_Min[i], component.m_Max[i]);
            }

            ImGui::Separator();
            ImGui::Text("Off-Mesh Links (%d)", static_cast<int>(component.m_Links.Num()));
            ImGui::TextDisabled("Point-to-point connections agents jump/drop/ladder across. Re-bake to apply.");
            if (ImGui::Button("Add Link"))
                component.m_Links.Emplace_GetRef();

            int removeIndex = -1;
            for (int i = 0; i < static_cast<int>(component.m_Links.Num()); ++i)
            {
                ImGui::PushID(i);
                auto& link = component.m_Links[static_cast<sizet>(i)];
                ImGui::DragFloat3("Start", &link.m_Start.x, 0.1f);
                ImGui::DragFloat3("End", &link.m_End.x, 0.1f);
                ImGui::DragFloat("Radius", &link.m_Radius, 0.01f, 0.01f, 100.0f);
                ImGui::Checkbox("Bidirectional", &link.m_Bidirectional);
                if (ImGui::Button("Remove Link"))
                    removeIndex = i;
                ImGui::Separator();
                ImGui::PopID();
            }
            if (removeIndex >= 0)
                component.m_Links.RemoveAt(removeIndex, 1, EAllowShrinking::No); });

        DrawComponent<NavAgentComponent>("Nav Agent", entity, [](auto& component)
                                         {
            ImGui::DragFloat("Radius", &component.m_Radius, 0.01f, 0.01f, 100.0f);
            ImGui::DragFloat("Height", &component.m_Height, 0.01f, 0.01f, 100.0f);
            ImGui::DragFloat("Max Speed", &component.m_MaxSpeed, 0.1f, 0.0f, 1000.0f);
            ImGui::DragFloat("Acceleration", &component.m_Acceleration, 0.1f, 0.0f, 1000.0f);
            ImGui::DragFloat("Stopping Distance", &component.m_StoppingDistance, 0.01f, 0.0f, 100.0f);
            ImGui::DragInt("Avoidance Priority", &component.m_AvoidancePriority, 1, 0, 100);
            ImGui::Checkbox("Lock Y Axis", &component.m_LockYAxis);
            ImGui::Checkbox("Use Root Motion", &component.m_UseRootMotion);
            ImGui::SetItemTooltip("The animation's root motion moves the agent; navigation only turns it toward the next corner.");
            ImGui::BeginDisabled(!component.m_UseRootMotion);
            ImGui::DragFloat("Turn Speed (rad/s)", &component.m_TurnSpeed, 0.05f, 0.0f, 100.0f);
            ImGui::EndDisabled();

            if (component.m_HasPath)
            {
                ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Has path (%d corners)", static_cast<int>(component.m_PathCorners.Num()));
            }
            else
            {
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "No active path");
            } });

        DrawComponent<GroomColliderComponent>("Groom Collider", entity, [](auto& component)
                                              {
            ImGui::Checkbox("Enabled##GroomCollider", &component.m_Enabled);
            ImGui::DragFloat("Radius##GroomCollider", &component.m_Radius, 0.001f, 0.001f, 10.0f, "%.3f m");
            ImGui::DragFloat("Half Height##GroomCollider", &component.m_HalfHeight, 0.001f, 0.0f, 10.0f, "%.3f m");
            ImGui::SetItemTooltip("0 is a sphere; otherwise a capsule along the entity's local Y.");
            ImGui::TextDisabled("Pushes every simulated coat it reaches out to its full radius."); });

        DrawComponent<PickVolumesComponent>("Pick Volumes", entity, [](auto& component)
                                            {
            ImGui::Checkbox("Enabled##PickVolumes", &component.m_Enabled);
            ImGui::DragFloat("Padding##PickVolumes", &component.m_Padding, 0.001f, 0.0f, 10.0f, "%.3f m");
            ImGui::DragFloat("Radius Scale##PickVolumes", &component.m_RadiusScale, 0.01f, 0.0f, 100.0f);
            char buffer[1024];
            ::memset(buffer, 0, sizeof(buffer));
            std::strncpy(buffer, component.m_Regions.c_str(), sizeof(buffer) - 1);
            if (ImGui::InputTextMultiline("Regions##PickVolumes", buffer, sizeof(buffer), ImVec2(0.0f, ImGui::GetTextLineHeight() * 5.0f)))
            {
                component.m_Regions = buffer;
            }
            ImGui::SetItemTooltip("Name: bone, bone; Name: bone -- a bone in no region answers with its own name."); });

        DrawComponent<BoidComponent>("Boid (Flocking)", entity, [](auto& component)
                                     {
            ImGui::SeparatorText("Motion");
            ImGui::DragFloat("Max Speed", &component.m_MaxSpeed, 0.1f, 0.0f, 1000.0f);
            ImGui::DragFloat("Max Force", &component.m_MaxForce, 0.1f, 0.0f, 10000.0f);
            ImGui::Checkbox("Lock Y Axis", &component.m_LockYAxis);
            ImGui::Checkbox("Face Velocity", &component.m_FaceVelocity);
            ImGui::DragFloat3("Velocity", &component.m_Velocity.x, 0.1f);

            ImGui::SeparatorText("Neighbourhood");
            // Neighbour radius drives the spatial hash's cell size, so a flock
            // with wildly mixed radii costs more per query than a uniform one.
            ImGui::DragFloat("Neighbor Radius", &component.m_NeighborRadius, 0.1f, 0.01f, 1000.0f);
            ImGui::DragFloat("Separation Radius", &component.m_SeparationRadius, 0.1f, 0.01f, 1000.0f);
            int maxNeighbors = static_cast<int>(component.m_MaxNeighbors);
            if (ImGui::DragInt("Max Neighbors", &maxNeighbors, 1, 1, 4096))
                component.m_MaxNeighbors = static_cast<u32>(std::clamp(maxNeighbors, 1, 4096));

            ImGui::SeparatorText("Weights");
            ImGui::DragFloat("Separation", &component.m_SeparationWeight, 0.05f, 0.0f, 100.0f);
            ImGui::DragFloat("Alignment", &component.m_AlignmentWeight, 0.05f, 0.0f, 100.0f);
            ImGui::DragFloat("Cohesion", &component.m_CohesionWeight, 0.05f, 0.0f, 100.0f);

            ImGui::SeparatorText("Goal");
            ImGui::DragFloat("Goal Weight", &component.m_GoalWeight, 0.05f, 0.0f, 100.0f);
            ImGui::DragFloat3("Goal Position", &component.m_GoalPosition.x, 0.1f);

            ImGui::SeparatorText("Obstacles");
            ImGui::DragFloat("Avoid Weight", &component.m_ObstacleAvoidWeight, 0.05f, 0.0f, 100.0f);
            ImGui::DragFloat("Avoid Radius", &component.m_ObstacleAvoidRadius, 0.1f, 0.0f, 1000.0f);

            // Runtime readout — recomputed by BoidSteering every tick. Zero
            // neighbours while a flock is clearly clustered means the radius is
            // smaller than the spacing, not that the hash is broken.
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "Neighbors this tick: %u", component.m_NeighborCount); });

        DrawComponent<BoidObstacleComponent>("Boid Obstacle", entity, [](auto& component)
                                             { ImGui::DragFloat("Radius", &component.m_Radius, 0.05f, 0.01f, 10000.0f); });

        DrawComponent<PlayerRigComponent>("Player Rig", entity, [](auto& component)
                                          {
            ImGui::SeparatorText("Look");
            ImGui::DragFloat("Sensitivity", &component.m_LookSensitivity, 0.005f, 0.0f, 10.0f, "%.3f deg/px");
            ImGui::Checkbox("Invert Y", &component.m_InvertLookY);
            ImGui::DragFloat("Min Pitch", &component.m_MinPitchDeg, 0.5f, -89.9f, 89.9f, "%.1f deg");
            ImGui::DragFloat("Max Pitch", &component.m_MaxPitchDeg, 0.5f, -89.9f, 89.9f, "%.1f deg");

            ImGui::SeparatorText("Movement");
            ImGui::DragFloat("Walk Speed", &component.m_WalkSpeed, 0.1f, 0.0f, 1000.0f, "%.2f m/s");
            ImGui::DragFloat("Sprint Multiplier", &component.m_SprintMultiplier, 0.05f, 1.0f, 100.0f);
            ImGui::DragFloat("Air Control", &component.m_AirControl, 0.01f, 0.0f, 1.0f);
            ImGui::Checkbox("Move Relative To Look", &component.m_MoveRelativeToLook);

            ImGui::SeparatorText("Body Facing");
            // The two are the first-person / third-person switch; yaw-with-look
            // is absolute and would fight face-move-direction, so it wins.
            ImGui::Checkbox("Yaw Body With Look (first person)", &component.m_YawBodyWithLook);
            ImGui::BeginDisabled(component.m_YawBodyWithLook);
            ImGui::Checkbox("Face Move Direction (third person)", &component.m_FaceMoveDirection);
            ImGui::DragFloat("Turn Rate", &component.m_TurnRateDeg, 5.0f, 0.0f, 3600.0f, "%.0f deg/s");
            ImGui::EndDisabled();

            ImGui::SeparatorText("Input");
            ImGui::Checkbox("Use Device Input", &component.m_UseDeviceInput);
            ImGui::BeginDisabled(!component.m_UseDeviceInput);
            ImGui::Checkbox("Capture Cursor", &component.m_CaptureCursor);
            ImGui::EndDisabled();
            if (!component.m_UseDeviceInput)
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                                   "Driven externally: a script/network must write moveInput,\n"
                                   "lookInput, sprint and jump every tick.");
            }

            ImGui::SeparatorText("Look State");
            ImGui::DragFloat("Yaw", &component.m_YawDeg, 1.0f, -180.0f, 180.0f, "%.1f deg");
            ImGui::DragFloat("Pitch", &component.m_PitchDeg, 1.0f, -89.9f, 89.9f, "%.1f deg");

            // Runtime readout — rewritten by the PlayerRig node every tick.
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "Planar speed: %.2f m/s  |  %s",
                               component.m_PlanarSpeed, component.m_Grounded ? "grounded" : "airborne"); });

        DrawComponent<CameraRigComponent>("Camera Rig (Spring Arm)", entity, [this](auto& component)
                                          {
            ImGui::SeparatorText("Target");
            DrawEntityReferenceField("Target", "CameraRigTarget", component.m_Target);
            ImGui::DragFloat3("Pivot Offset", &component.m_PivotOffset.x, 0.05f);

            // Which way the target counts as facing. Auto asks the target's own
            // components (a boat / car / aircraft is +Z forward, everything else
            // is -Z) — issue #897. The override is for a proxy transform that
            // carries a vehicle's heading but has no vehicle component to be
            // recognised by.
            {
                static constexpr const char* kForwardLabels[] = { "Auto (from target's components)",
                                                                  "-Z forward (camera / player)",
                                                                  "+Z forward (Jolt vehicle)" };
                int forwardIndex = static_cast<int>(component.m_TargetForward);
                if (forwardIndex < 0 || forwardIndex > 2)
                    forwardIndex = 0;
                if (ImGui::Combo("Target Forward", &forwardIndex, kForwardLabels, IM_ARRAYSIZE(kForwardLabels)))
                    component.m_TargetForward = static_cast<ForwardConvention>(forwardIndex);
            }

            ImGui::SeparatorText("Boom");
            ImGui::DragFloat("Length", &component.m_BoomLength, 0.05f, 0.0f, 1000.0f, "%.2f m");
            if (component.m_BoomLength <= 0.0f)
            {
                ImGui::TextColored(ImVec4(0.6f, 0.8f, 0.6f, 1.0f),
                                   "Length 0 = first person (camera sits at the pivot).");
            }
            ImGui::Checkbox("Collision Pull-In", &component.m_CollisionEnabled);
            ImGui::BeginDisabled(!component.m_CollisionEnabled || component.m_BoomLength <= 0.0f);
            ImGui::DragFloat("Probe Radius", &component.m_ProbeRadius, 0.01f, 0.0f, 10.0f, "%.2f m");
            ImGui::DragFloat("Min Length", &component.m_MinBoomLength, 0.05f, 0.0f, 1000.0f, "%.2f m");
            ImGui::DragFloat("Return Speed", &component.m_BoomReturnSpeed, 0.1f, 0.0f, 1000.0f, "%.2f m/s");
            ImGui::EndDisabled();

            ImGui::SeparatorText("Feel");
            ImGui::DragFloat("Smooth Time", &component.m_PositionSmoothTime, 0.005f, 0.0f, 10.0f, "%.3f s");
            ImGui::DragFloat("Head Bob Amplitude", &component.m_HeadBobAmplitude, 0.002f, 0.0f, 1.0f, "%.3f m");
            ImGui::DragFloat("Head Bob Frequency", &component.m_HeadBobFrequency, 0.05f, 0.0f, 50.0f, "%.2f /m");
            ImGui::DragFloat("Fallback Pitch", &component.m_FallbackPitchDeg, 0.5f, -89.9f, 89.9f, "%.1f deg");
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                               "Fallback pitch applies only when the target has no Player Rig.");

            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "Current boom: %.2f m",
                               component.m_CurrentBoomLength); });

        DrawComponent<BehaviorTreeComponent>("Behavior Tree", entity, [](auto& component)
                                             {
            if (component.BehaviorTreeAssetHandle != 0)
            {
                auto metadata = AssetManager::GetAssetMetadata(component.BehaviorTreeAssetHandle);
                if (metadata.IsValid())
                    ImGui::Text("Asset: %s", metadata.FilePath.filename().string().c_str());
                else
                    ImGui::Text("Asset: <invalid handle>");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "No behavior tree assigned");
            }

            if (ImGui::Button("Browse...##BTAsset"))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "Behavior Tree (*.olobt)\0*.olobt\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                    if (assetManager)
                    {
                        AssetHandle importedHandle = assetManager->ImportAsset(filepath);
                        if (importedHandle != 0)
                        {
                            auto metadata = AssetManager::GetAssetMetadata(importedHandle);
                            if (metadata.Type == AssetType::BehaviorTree)
                                component.BehaviorTreeAssetHandle = importedHandle;
                        }
                    }
                }
            }

            if (component.BehaviorTreeAssetHandle != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##BT"))
                    component.BehaviorTreeAssetHandle = 0;
            }

            if (component.IsRunning)
                ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Running");
            else
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "Not running"); });

        DrawComponent<StateMachineComponent>("State Machine", entity, [](auto& component)
                                             {
            if (component.StateMachineAssetHandle != 0)
            {
                auto metadata = AssetManager::GetAssetMetadata(component.StateMachineAssetHandle);
                if (metadata.IsValid())
                    ImGui::Text("Asset: %s", metadata.FilePath.filename().string().c_str());
                else
                    ImGui::Text("Asset: <invalid handle>");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "No state machine assigned");
            }

            if (ImGui::Button("Browse...##FSMAsset"))
            {
                std::string filepath = FileDialogs::OpenFile(
                    "State Machine (*.olofsm)\0*.olofsm\0"
                    "All Files (*.*)\0*.*\0");
                if (!filepath.empty())
                {
                    auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                    if (assetManager)
                    {
                        AssetHandle importedHandle = assetManager->ImportAsset(filepath);
                        if (importedHandle != 0)
                        {
                            auto metadata = AssetManager::GetAssetMetadata(importedHandle);
                            if (metadata.Type == AssetType::StateMachine)
                                component.StateMachineAssetHandle = importedHandle;
                        }
                    }
                }
            }

            if (component.StateMachineAssetHandle != 0)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear##FSM"))
                    component.StateMachineAssetHandle = 0;
            }

            if (component.RuntimeFSM && component.RuntimeFSM->IsStarted())
            {
                ImGui::Text("Current State: %s", component.RuntimeFSM->GetCurrentStateID().c_str());
            }
            else
            {
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "Not started");
            } });

        DrawComponent<GoapAgentComponent>("GOAP Agent", entity, [](auto& component)
                                          {
            ImGui::Checkbox("Enabled", &component.Enabled);

            // The runtime brain (actions/goals) is built programmatically — from
            // a Lua script's OnCreate or from native gameplay code — so the
            // inspector reflects live planner state rather than authoring it.
            if (component.RuntimeAgent)
            {
                const auto& agent = *component.RuntimeAgent;
                ImGui::Text("Actions: %zu   Goals: %zu",
                            agent.Actions().size(), agent.Goals().size());

                const std::string& goal = agent.CurrentGoalName();
                if (agent.HasPlan() && !goal.empty())
                {
                    ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "Goal: %s", goal.c_str());
                    ImGui::Text("Plan: step %zu / %zu",
                                agent.CurrentStepIndex() + 1, agent.CurrentPlan().Length());
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "Idle (no active plan)");
                }
                ImGui::Text("Goals achieved: %u", agent.GoalsAchieved());
            }
            else
            {
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                                   "No runtime agent — build one from a script (see");
                ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                                   "  LuaGoapHungryNPC.lua) or native code, then press Play.");
            } });

        DrawComponent<PerceptibleComponent>("Perceptible", entity, [](auto& component)
                                            {
            ImGui::DragInt("Team", &component.Team);
            ImGui::Checkbox("Is Perceptible", &component.IsPerceptible);
            ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f),
                               "Marks this entity as sensable by AI sight."); });

        DrawComponent<PerceptionComponent>("Perception", entity, [](auto& component)
                                           {
            ImGui::DragFloat("Sight Range", &component.SightRange, 0.1f, 0.0f, 100000.0f);
            ImGui::DragFloat("FOV (degrees)", &component.FovDegrees, 1.0f, 0.0f, 360.0f);
            ImGui::DragFloat3("Eye Offset", glm::value_ptr(component.EyeOffset), 0.05f);
            ImGui::Checkbox("Require Line Of Sight", &component.RequireLineOfSight);
            ImGui::DragInt("Perceiver Team", &component.PerceiverTeam);
            ImGui::Checkbox("Detect Same Team", &component.DetectSameTeam);
            ImGui::Separator(); // below: read-only live sensor result, filled each tick by PerceptionSystem
            if (component.HasVisibleTarget)
            {
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "Target visible: %llu", static_cast<unsigned long long>(static_cast<u64>(component.VisibleTarget)));
            }
            else
            {
                ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "No target in sight");
            }
            if (component.HasLastKnownPosition)
            {
                ImGui::Text("Last seen (%.2f, %.2f, %.2f), %.1fs ago", component.LastKnownPosition.x, component.LastKnownPosition.y, component.LastKnownPosition.z, component.TimeSinceLastSeen);
            } });

        DrawComponent<InventoryComponent>("Inventory", entity, [](auto& component)
                                          {
            if (i32 capacity = component.PlayerInventory.GetCapacity(); ImGui::DragInt("Capacity", &capacity, 1, 1, 1000))
                component.PlayerInventory.SetCapacity(capacity);

            ImGui::DragFloat("Max Weight", &component.PlayerInventory.MaxWeight, 0.1f, 0.0f, 10000.0f);
            ImGui::DragInt("Currency", &component.Currency, 1, 0, 999999);

            ImGui::Separator();
            ImGui::Text("Used Slots: %d / %d", component.PlayerInventory.GetUsedSlots(), component.PlayerInventory.GetCapacity());
            ImGui::Text("Total Weight: %.1f", component.PlayerInventory.GetTotalWeight());

            // Show inventory grid
            if (ImGui::TreeNode("Inventory Slots"))
            {
                for (i32 slot = 0; slot < component.PlayerInventory.GetCapacity(); ++slot)
                {
                    const auto* item = component.PlayerInventory.GetItemAtSlot(slot);
                    if (item)
                    {
                        const auto* def = ItemDatabase::Get(item->ItemDefinitionID);
                        std::string label = def ? def->DisplayName : item->ItemDefinitionID;
                        ImGui::Text("[%d] %s x%d", slot, label.c_str(), item->StackCount);

                        if (def && ImGui::IsItemHovered())
                        {
                            ImGui::BeginTooltip();
                            ImGui::Text("%s", def->Description.c_str());
                            ImGui::Text("Category: %s | Rarity: %s",
                                        ItemCategoryToString(def->Category),
                                        ItemRarityToString(def->Rarity));
                            if (item->Durability >= 0.0f)
                                ImGui::Text("Durability: %.0f / %.0f", item->Durability, item->MaxDurability);
                            ImGui::EndTooltip();
                        }
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 0.5f), "[%d] (empty)", slot);
                    }
                }
                ImGui::TreePop();
            }

            // Show equipment
            if (ImGui::TreeNode("Equipment"))
            {
                for (i32 i = 0; i < EquipmentSlots::SlotCount; ++i)
                {
                    auto eqSlot = static_cast<EquipmentSlots::Slot>(i);
                    const auto* item = component.Equipment.GetEquipped(eqSlot);
                    if (item)
                    {
                        const auto* def = ItemDatabase::Get(item->ItemDefinitionID);
                        std::string label = def ? def->DisplayName : item->ItemDefinitionID;
                        ImGui::Text("%s: %s", EquipmentSlots::SlotToString(eqSlot), label.c_str());
                    }
                    else
                    {
                        ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 0.5f), "%s: (empty)",
                                           EquipmentSlots::SlotToString(eqSlot));
                    }
                }
                ImGui::TreePop();
            }

            // Attribute summary
            if (ImGui::TreeNode("Equipment Bonuses"))
            {
                if (auto modifiers = component.Equipment.GetAllAttributeModifiers(); modifiers.empty())
                {
                    ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "No bonuses");
                }
                else
                {
                    for (auto const& [attr, val] : modifiers)
                        ImGui::Text("%s: %+.1f", attr.c_str(), val);
                }
                ImGui::TreePop();
            } });

        DrawComponent<ItemPickupComponent>("Item Pickup", entity, [](auto& component)
                                           {
            ImGui::InputText("Item ID", &component.Item.ItemDefinitionID);

            const auto* def = ItemDatabase::Get(component.Item.ItemDefinitionID);
            if (!component.Item.ItemDefinitionID.empty() && !def)
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Unknown item definition");

            i32 maxStack = def ? std::max(def->MaxStackSize, 1) : 9999;
            ImGui::DragInt("Stack Count", &component.Item.StackCount, 1, 1, maxStack);
            component.Item.StackCount = std::clamp(component.Item.StackCount, 1, maxStack);
            ImGui::DragFloat("Pickup Radius", &component.PickupRadius, 0.1f, 0.0f, 100.0f);
            ImGui::Checkbox("Auto Pickup", &component.AutoPickup);
            ImGui::DragFloat("Despawn Timer", &component.DespawnTimer, 0.5f, -1.0f, 600.0f);
            if (component.DespawnTimer < 0.0f)
                ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "(never despawns)"); });

        DrawComponent<ItemContainerComponent>("Item Container", entity, [](auto& component)
                                              {
            if (i32 capacity = component.Contents.GetCapacity(); ImGui::DragInt("Capacity", &capacity, 1, 1, 1000))
                component.Contents.SetCapacity(capacity);

            ImGui::Checkbox("Is Shop", &component.IsShop);

            ImGui::InputText("Loot Table ID", &component.LootTableID);

            ImGui::Separator();
            ImGui::Text("Used: %d / %d", component.Contents.GetUsedSlots(), component.Contents.GetCapacity());

            if (ImGui::TreeNode("Container Items"))
            {
                for (i32 slot = 0; slot < component.Contents.GetCapacity(); ++slot)
                {
                    const auto* item = component.Contents.GetItemAtSlot(slot);
                    if (item)
                    {
                        const auto* def = ItemDatabase::Get(item->ItemDefinitionID);
                        std::string label = def ? def->DisplayName : item->ItemDefinitionID;
                        ImGui::Text("[%d] %s x%d", slot, label.c_str(), item->StackCount);
                    }
                }
                ImGui::TreePop();
            } });

        DrawComponent<QuestJournalComponent>("Quest Journal", entity, [](auto& component)
                                             {
            auto activeQuests = component.Journal.GetActiveQuests();
            auto completedQuests = component.Journal.GetCompletedQuests();

            ImGui::Text("Active Quests: %d", static_cast<int>(activeQuests.size()));
            ImGui::Text("Completed Quests: %d", static_cast<int>(completedQuests.size()));

            if (ImGui::TreeNode("Active Quests"))
            {
                for (auto const& questId : activeQuests)
                {
                    if (ImGui::TreeNode(questId.c_str()))
                    {
                        ImGui::Text("Stage: %d", component.Journal.GetCurrentStageIndex(questId));

                        auto const& states = component.Journal.GetActiveQuestStates();
                        if (auto it = states.find(questId); it != states.end())
                        {
                            for (auto const& obj : it->second.ObjectiveStates)
                            {
                                if (!obj.IsHidden)
                                {
                                    ImVec4 color = obj.IsCompleted ? ImVec4(0.2f, 0.8f, 0.2f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
                                    ImGui::TextColored(color, "%s [%d/%d] %s",
                                        obj.Description.c_str(),
                                        obj.CurrentCount,
                                        obj.RequiredCount,
                                        obj.IsCompleted ? "(done)" : "");
                                }
                            }

                            if (it->second.Definition.TimeLimit > 0.0f)
                            {
                                f32 remaining = it->second.Definition.TimeLimit - it->second.ElapsedTime;
                                ImGui::Text("Time remaining: %.1fs", remaining);
                            }
                        }
                        ImGui::TreePop();
                    }
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Completed Quests"))
            {
                for (auto const& questId : completedQuests)
                {
                    ImGui::Text("%s", questId.c_str());
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Tags"))
            {
                for (auto const& tag : component.Journal.GetTags())
                {
                    ImGui::Text("%s", tag.c_str());
                }
                ImGui::TreePop();
            } });

        DrawComponent<QuestGiverComponent>("Quest Giver", entity, [](auto& component)
                                           {
            ImGui::InputText("Marker Icon", &component.QuestMarkerIcon);

            if (ImGui::TreeNode("Offered Quests"))
            {
                for (size_t i = 0; i < component.OfferedQuestIDs.size(); ++i)
                {
                    std::string label = "##offered" + std::to_string(i);
                    ImGui::InputText(label.c_str(), &component.OfferedQuestIDs[i]);
                    ImGui::SameLine();
                    std::string removeLabel = "X##removeOffered" + std::to_string(i);
                    if (ImGui::SmallButton(removeLabel.c_str()))
                    {
                        component.OfferedQuestIDs.erase(component.OfferedQuestIDs.begin() + static_cast<ptrdiff_t>(i));
                        ImGui::TreePop();
                        return;
                    }
                }
                if (ImGui::SmallButton("Add Offered Quest"))
                    component.OfferedQuestIDs.emplace_back();
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Turn-In Quests"))
            {
                for (size_t i = 0; i < component.TurnInQuestIDs.size(); ++i)
                {
                    std::string label = "##turnin" + std::to_string(i);
                    ImGui::InputText(label.c_str(), &component.TurnInQuestIDs[i]);
                    ImGui::SameLine();
                    std::string removeLabel = "X##removeTurnIn" + std::to_string(i);
                    if (ImGui::SmallButton(removeLabel.c_str()))
                    {
                        component.TurnInQuestIDs.erase(component.TurnInQuestIDs.begin() + static_cast<ptrdiff_t>(i));
                        ImGui::TreePop();
                        return;
                    }
                }
                if (ImGui::SmallButton("Add Turn-In Quest"))
                    component.TurnInQuestIDs.emplace_back();
                ImGui::TreePop();
            } });

        DrawComponent<AbilityComponent>("Gameplay Ability", entity, [entity, scene = m_Context](auto& component) mutable
                                        {
            // Attributes section
            if (ImGui::TreeNode("Attributes"))
            {
                auto attrNames = component.Attributes.GetAttributeNames();
                for (auto const& name : attrNames)
                {
                    f32 baseVal = component.Attributes.GetBaseValue(name);
                    f32 currentVal = component.Attributes.GetCurrentValue(name);

                    ImGui::Text("%s", name.c_str());
                    ImGui::SameLine(150.0f);

                    std::string baseLabel = "##base_" + name;
                    ImGui::SetNextItemWidth(80.0f);
                    if (ImGui::DragFloat(baseLabel.c_str(), &baseVal, 0.1f))
                    {
                        component.Attributes.SetBaseValue(name, baseVal);
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Base Value");

                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "= %.1f", currentVal);

                    auto const& mods = component.Attributes.GetModifiers(name);
                    if (!mods.empty() && ImGui::IsItemHovered())
                    {
                        ImGui::BeginTooltip();
                        for (auto const& mod : mods)
                        {
                            const char* opStr = mod.Op == AttributeModifier::Operation::Add ? "+" :
                                               mod.Op == AttributeModifier::Operation::Multiply ? "x" : "=";
                            ImGui::Text("%s %.1f [%s]", opStr, mod.Magnitude, mod.Source.GetTagString().c_str());
                        }
                        ImGui::EndTooltip();
                    }
                }

                // Add attribute
                static char newAttrName[64] = "";
                static f32 newAttrValue = 0.0f;
                ImGui::Separator();
                ImGui::SetNextItemWidth(100.0f);
                ImGui::InputText("##newAttrName", newAttrName, 64);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(60.0f);
                ImGui::DragFloat("##newAttrValue", &newAttrValue, 0.1f);
                ImGui::SameLine();
                if (ImGui::SmallButton("Add Attribute") && newAttrName[0] != '\0')
                {
                    component.Attributes.DefineAttribute(newAttrName, newAttrValue);
                    newAttrName[0] = '\0';
                    newAttrValue = 0.0f;
                }
                ImGui::TreePop();
            }

            // Tags section
            if (ImGui::TreeNode("Owned Tags"))
            {
                for (auto const& tag : component.OwnedTags.GetTags())
                {
                    ImGui::Text("%s", tag.GetTagString().c_str());
                }
                static char newTag[128] = "";
                ImGui::InputText("##newTag", newTag, 128);
                ImGui::SameLine();
                if (ImGui::SmallButton("Add Tag") && newTag[0] != '\0')
                {
                    component.OwnedTags.AddTag(GameplayTag(std::string(newTag)));
                    newTag[0] = '\0';
                }
                ImGui::TreePop();
            }

            // Abilities section
            if (ImGui::TreeNode("Abilities"))
            {
                for (size_t i = 0; i < component.Abilities.size(); ++i)
                {
                    auto& ability = component.Abilities[i];
                    auto const& def = ability.Definition;
                    std::string label = def.Name.empty() ? ("Ability " + std::to_string(i)) : def.Name;
                    if (ability.IsActive)
                        label += " [ACTIVE]";

                    if (ImGui::TreeNode(("##ability" + std::to_string(i)).c_str(), "%s", label.c_str()))
                    {
                        ImGui::InputText("Name", &ability.Definition.Name);

                        static char tagBuf[128];
                        std::string tagStr = def.AbilityTag.GetTagString();
                        std::strncpy(tagBuf, tagStr.c_str(), sizeof(tagBuf) - 1);
                        tagBuf[sizeof(tagBuf) - 1] = '\0';
                        if (ImGui::InputText("Ability Tag", tagBuf, 128))
                        {
                            ability.Definition.AbilityTag = GameplayTag(std::string(tagBuf));
                        }

                        ImGui::DragFloat("Cooldown", &ability.Definition.CooldownDuration, 0.1f, 0.0f, 600.0f);
                        ImGui::DragFloat("Resource Cost", &ability.Definition.ResourceCost, 0.1f, 0.0f, 10000.0f);
                        ImGui::InputText("Cost Attribute", &ability.Definition.CostAttribute);
                        ImGui::Checkbox("Channeled", &ability.Definition.IsChanneled);
                        if (ability.Definition.IsChanneled)
                        {
                            ImGui::DragFloat("Channel Duration", &ability.Definition.ChannelDuration, 0.1f, 0.0f, 60.0f);
                        }
                        ImGui::Checkbox("Toggled", &ability.Definition.IsToggled);

                        // Tag arrays
                        auto drawTagList = [&i](const char* label, GameplayTagContainer& tagContainer, const char* id)
                        {
                            std::string treeId = std::string(label) + "##" + id + std::to_string(i);
                            if (ImGui::TreeNode(treeId.c_str(), "%s (%zu)", label, tagContainer.GetTags().size()))
                            {
                                auto const& tags = tagContainer.GetTags();
                                for (size_t t = 0; t < tags.size(); ++t)
                                {
                                    ImGui::Text("  %s", tags[t].GetTagString().c_str());
                                    ImGui::SameLine();
                                    if (ImGui::SmallButton(("X##" + std::string(id) + std::to_string(i) + "_" + std::to_string(t)).c_str()))
                                    {
                                        tagContainer.RemoveTag(tags[t]);
                                        ImGui::TreePop();
                                        return;
                                    }
                                }
                                static char newTagBuf[128] = {};
                                ImGui::InputText(("##new" + std::string(id) + std::to_string(i)).c_str(), newTagBuf, 128);
                                ImGui::SameLine();
                                if (ImGui::SmallButton(("Add##" + std::string(id) + std::to_string(i)).c_str()) && newTagBuf[0] != '\0')
                                {
                                    tagContainer.AddTag(GameplayTag(std::string(newTagBuf)));
                                    newTagBuf[0] = '\0';
                                }
                                ImGui::TreePop();
                            }
                        };
                        drawTagList("Required Tags", ability.Definition.RequiredTags, "reqTag");
                        drawTagList("Blocked Tags", ability.Definition.BlockedTags, "blkTag");
                        drawTagList("Activation Granted Tags", ability.Definition.ActivationGrantedTags, "actTag");

                        // Activation Effects
                        if (std::string effectsTreeId = "Activation Effects##abilEffects" + std::to_string(i); ImGui::TreeNode(effectsTreeId.c_str(), "Activation Effects (%zu)", ability.Definition.ActivationEffects.size()))
                        {
                            for (size_t e = 0; e < ability.Definition.ActivationEffects.size(); ++e)
                            {
                                auto& effect = ability.Definition.ActivationEffects[e];
                                std::string effLabel = effect.Name.empty() ? ("Effect " + std::to_string(e)) : effect.Name;
                                std::string effId = "##abilEffect" + std::to_string(i) + "_" + std::to_string(e);
                                if (ImGui::TreeNode(effId.c_str(), "%s", effLabel.c_str()))
                                {
                                    ImGui::InputText("Name", &effect.Name);
                                    int durType = static_cast<int>(effect.Policy.DurationType);
                                    if (const char* durTypes[] = { "Instant", "HasDuration", "Infinite" }; ImGui::Combo("Duration Type", &durType, durTypes, 3))
                                    {
                                        effect.Policy.DurationType = static_cast<GameplayEffectPolicy::Duration>(durType);
                                    }
                                    if (effect.Policy.DurationType == GameplayEffectPolicy::Duration::HasDuration)
                                    {
                                        ImGui::DragFloat("Duration", &effect.Policy.DurationSeconds, 0.1f, 0.0f, 600.0f);
                                    }
                                    ImGui::Checkbox("Periodic", &effect.Policy.IsPeriodic);
                                    if (effect.Policy.IsPeriodic)
                                    {
                                        ImGui::DragFloat("Period", &effect.Policy.PeriodSeconds, 0.1f, 0.01f, 60.0f);
                                    }
                                    ImGui::DragInt("Max Stacks", &effect.MaxStacks, 1.0f, 1, 99);

                                    // Modifiers
                                    for (size_t m = 0; m < effect.Modifiers.size(); ++m)
                                    {
                                        auto& mod = effect.Modifiers[m];
                                        ImGui::PushID(static_cast<int>(m));
                                        ImGui::InputText("Attribute", &mod.AttributeName);
                                        int op = static_cast<int>(mod.Op);
                                        const char* ops[] = { "Add", "Multiply", "Override" };
                                        ImGui::Combo("Op", &op, ops, 3);
                                        mod.Op = static_cast<AttributeModifier::Operation>(op);
                                        ImGui::DragFloat("Magnitude", &mod.Magnitude, 0.1f);
                                        ImGui::SameLine();
                                        if (ImGui::SmallButton("X"))
                                        {
                                            effect.Modifiers.erase(effect.Modifiers.begin() + static_cast<ptrdiff_t>(m));
                                            ImGui::PopID();
                                            break;
                                        }
                                        ImGui::PopID();
                                    }
                                    if (ImGui::SmallButton("Add Modifier"))
                                    {
                                        effect.Modifiers.emplace_back();
                                    }

                                    ImGui::SameLine();
                                    if (ImGui::SmallButton(("Remove Effect##" + std::to_string(e)).c_str()))
                                    {
                                        ability.Definition.ActivationEffects.erase(ability.Definition.ActivationEffects.begin() + static_cast<ptrdiff_t>(e));
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        return;
                                    }
                                    ImGui::TreePop();
                                }
                            }
                            if (ImGui::SmallButton("Add Effect"))
                            {
                                ability.Definition.ActivationEffects.emplace_back();
                            }
                            ImGui::TreePop();
                        }

                        // Target Activation Effects
                        if (std::string targetEffectsTreeId = "Target Effects##abilTargetEffects" + std::to_string(i); ImGui::TreeNode(targetEffectsTreeId.c_str(), "Target Effects (%zu)", ability.Definition.TargetActivationEffects.size()))
                        {
                            ImGui::TextDisabled("Applied to the target (via TryActivateAbilityOnTarget).");
                            ImGui::TextDisabled("If empty, ActivationEffects are used instead.");
                            for (size_t e = 0; e < ability.Definition.TargetActivationEffects.size(); ++e)
                            {
                                auto& effect = ability.Definition.TargetActivationEffects[e];
                                std::string effLabel = effect.Name.empty() ? ("Effect " + std::to_string(e)) : effect.Name;
                                std::string effId = "##abilTargetEffect" + std::to_string(i) + "_" + std::to_string(e);
                                if (ImGui::TreeNode(effId.c_str(), "%s", effLabel.c_str()))
                                {
                                    ImGui::InputText("Name", &effect.Name);
                                    int durType = static_cast<int>(effect.Policy.DurationType);
                                    if (const char* durTypes[] = { "Instant", "HasDuration", "Infinite" }; ImGui::Combo("Duration Type", &durType, durTypes, 3))
                                    {
                                        effect.Policy.DurationType = static_cast<GameplayEffectPolicy::Duration>(durType);
                                    }
                                    if (effect.Policy.DurationType == GameplayEffectPolicy::Duration::HasDuration)
                                    {
                                        ImGui::DragFloat("Duration", &effect.Policy.DurationSeconds, 0.1f, 0.0f, 600.0f);
                                    }
                                    ImGui::Checkbox("Periodic", &effect.Policy.IsPeriodic);
                                    if (effect.Policy.IsPeriodic)
                                    {
                                        ImGui::DragFloat("Period", &effect.Policy.PeriodSeconds, 0.1f, 0.01f, 60.0f);
                                    }
                                    ImGui::DragInt("Max Stacks", &effect.MaxStacks, 1.0f, 1, 99);

                                    for (size_t m = 0; m < effect.Modifiers.size(); ++m)
                                    {
                                        auto& mod = effect.Modifiers[m];
                                        ImGui::PushID(static_cast<int>(m));
                                        ImGui::InputText("Attribute", &mod.AttributeName);
                                        int op = static_cast<int>(mod.Op);
                                        const char* ops[] = { "Add", "Multiply", "Override" };
                                        ImGui::Combo("Op", &op, ops, 3);
                                        mod.Op = static_cast<AttributeModifier::Operation>(op);
                                        ImGui::DragFloat("Magnitude", &mod.Magnitude, 0.1f);
                                        ImGui::SameLine();
                                        if (ImGui::SmallButton("X"))
                                        {
                                            effect.Modifiers.erase(effect.Modifiers.begin() + static_cast<ptrdiff_t>(m));
                                            ImGui::PopID();
                                            break;
                                        }
                                        ImGui::PopID();
                                    }
                                    if (ImGui::SmallButton("Add Modifier"))
                                    {
                                        effect.Modifiers.emplace_back();
                                    }

                                    ImGui::SameLine();
                                    if (ImGui::SmallButton(("Remove Effect##t" + std::to_string(e)).c_str()))
                                    {
                                        ability.Definition.TargetActivationEffects.erase(ability.Definition.TargetActivationEffects.begin() + static_cast<ptrdiff_t>(e));
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        ImGui::TreePop();
                                        return;
                                    }
                                    ImGui::TreePop();
                                }
                            }
                            if (ImGui::SmallButton("Add Target Effect"))
                            {
                                ability.Definition.TargetActivationEffects.emplace_back();
                            }
                            ImGui::TreePop();
                        }

                        // Show cooldown status
                        if (component.Cooldowns.IsOnCooldown(def.AbilityTag))
                        {
                            f32 remaining = component.Cooldowns.GetRemainingCooldown(def.AbilityTag);
                            f32 fraction = component.Cooldowns.GetCooldownFraction(def.AbilityTag);
                            ImGui::ProgressBar(fraction, ImVec2(-1, 0), ("CD: " + std::to_string(remaining) + "s").c_str());
                        }

                        ImGui::SameLine();
                        if (std::string removeLabel = "X##removeAbility" + std::to_string(i); ImGui::SmallButton(removeLabel.c_str()))
                        {
                            if (ability.IsActive)
                            {
                                GameplayAbilitySystem::CancelAbility(scene.get(), entity, ability.Definition.AbilityTag);
                            }
                            component.Cooldowns.ResetCooldown(ability.Definition.AbilityTag);
                            component.Abilities.erase(component.Abilities.begin() + static_cast<ptrdiff_t>(i));
                            ImGui::TreePop();
                            ImGui::TreePop();
                            return;
                        }

                        ImGui::TreePop();
                    }
                }
                if (ImGui::SmallButton("Add Ability"))
                {
                    component.Abilities.emplace_back();
                }
                ImGui::TreePop();
            }

            // Active Effects section
            if (ImGui::TreeNode("Active Effects"))
            {
                auto const& effects = component.ActiveEffects.GetActiveEffects();
                if (effects.empty())
                {
                    ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "No active effects");
                }
                for (auto const& ae : effects)
                {
                    std::string durStr;
                    if (ae.Definition.Policy.DurationType == GameplayEffectPolicy::Duration::HasDuration)
                        durStr = std::to_string(ae.RemainingDuration) + "s remaining";
                    else if (ae.Definition.Policy.DurationType == GameplayEffectPolicy::Duration::Infinite)
                        durStr = "Infinite";
                    else { /* No additional handling required. */ }

                    ImGui::Text("%s (x%d) %s", ae.Definition.Name.c_str(), ae.CurrentStacks, durStr.c_str());
                }
                ImGui::TreePop();
            }

            // Quick setup
            ImGui::Separator();
            if (ImGui::Button("Init Default RPG Attributes"))
            {
                component.InitializeDefaultRPGAttributes(100.0f, 50.0f, 10.0f, 5.0f);
            } });

        DrawComponent<ProgressionComponent>("Progression", entity, [this, entity, scene = m_Context](auto& component) mutable
                                            {
            // --- Level / XP ---
            if (ImGui::DragInt("Level", &component.Level, 0.1f))
            {
                component.Level = std::max(component.Level, 1);
            }
            if (ImGui::DragInt("Current XP", &component.CurrentXP, 1.0f))
            {
                component.CurrentXP = std::max(component.CurrentXP, 0);
            }

            // XP progress toward the next level. GetXPToNextLevel returns 0 at
            // the level cap — show a full "MAX" bar there (also guards the
            // divide by zero).
            {
                i32 const xpToNext = ProgressionSystem::GetXPToNextLevel(scene.get(), entity);
                if (xpToNext > 0)
                {
                    // i64 sum: both operands can individually approach the i32
                    // saturation cap, so the total must not wrap.
                    i64 const levelTotal = static_cast<i64>(component.CurrentXP) + xpToNext;
                    f32 const fraction = static_cast<f32>(component.CurrentXP) / static_cast<f32>(levelTotal);
                    std::string overlay = "Level " + std::to_string(component.Level) + " - " +
                                          std::to_string(component.CurrentXP) + "/" + std::to_string(levelTotal) + " XP";
                    ImGui::ProgressBar(fraction, ImVec2(-1, 0), overlay.c_str());
                }
                else
                {
                    std::string overlay = "Level " + std::to_string(component.Level) + " - MAX";
                    ImGui::ProgressBar(1.0f, ImVec2(-1, 0), overlay.c_str());
                }
            }

            if (ImGui::SmallButton("Grant 100 XP"))
            {
                // Queued into PendingXP; resolved on the next Progression tick
                // while the scene is playing.
                ProgressionSystem::GrantExperience(scene.get(), entity, 100);
            }

            // --- Point pools / bounty ---
            if (ImGui::DragInt("Attribute Points", &component.AttributePoints, 1.0f))
            {
                component.AttributePoints = std::max(component.AttributePoints, 0);
            }
            if (ImGui::DragInt("Skill Points", &component.SkillPoints, 1.0f))
            {
                component.SkillPoints = std::max(component.SkillPoints, 0);
            }
            if (ImGui::DragInt("XP Bounty", &component.XPBounty, 1.0f))
            {
                component.XPBounty = std::max(component.XPBounty, 0);
            }
            ImGui::Checkbox("Heal On Level Up", &component.HealOnLevelUp);

            // --- Class ---
            ImGui::Separator();
            ImGui::InputText("Class ID", &component.ClassID);
            if (ImGui::Button("Initialize From Class"))
            {
                if (!ProgressionSystem::InitializeFromClass(scene.get(), entity))
                {
                    OLO_CORE_WARN("Progression inspector: InitializeFromClass failed for class '{}'", component.ClassID);
                }
            }
            if (component.ClassDatabaseHandle == 0)
            {
                ImGui::TextDisabled("Assign a Character Class Database below to initialize from a class.");
            }

            // --- Asset reference slots (DialogueComponent pattern) ---
            auto drawAssetSlot = [](const char* label, const char* idSuffix, const char* fileFilter,
                                    const char* extension, AssetType expectedType, AssetHandle& handle)
            {
                ImGui::PushID(idSuffix);

                ImGui::Text("%s:", label);
                ImGui::SameLine();
                if (handle != 0)
                {
                    auto metadata = AssetManager::GetAssetMetadata(handle);
                    if (metadata.IsValid())
                        ImGui::Text("%s", metadata.FilePath.filename().string().c_str());
                    else
                        ImGui::Text("<invalid handle>");
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "<none>");
                }

                // Browse button
                if (ImGui::Button("Browse..."))
                {
                    std::string filepath = FileDialogs::OpenFile(fileFilter);
                    if (!filepath.empty())
                    {
                        auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                        if (assetManager)
                        {
                            AssetHandle importedHandle = assetManager->ImportAsset(filepath);
                            if (importedHandle != 0 && AssetManager::GetAssetType(importedHandle) == expectedType)
                                handle = importedHandle;
                            else if (importedHandle != 0)
                                OLO_CORE_WARN("Imported asset is not a {}", AssetUtils::AssetTypeToString(expectedType));
                        }
                    }
                }

                // Drag-drop target (also accepts drops on the Browse button)
                if (ImGui::BeginDragDropTarget())
                {
                    if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM"))
                    {
                        std::filesystem::path assetPath = PathFromUtf8Payload(*payload);
                        if (assetPath.extension() == extension)
                        {
                            auto assetManager = Project::GetAssetManager().As<EditorAssetManager>();
                            if (assetManager)
                            {
                                AssetHandle importedHandle = assetManager->ImportAsset(assetPath);
                                if (importedHandle != 0 && AssetManager::GetAssetType(importedHandle) == expectedType)
                                    handle = importedHandle;
                                else if (importedHandle != 0)
                                    OLO_CORE_WARN("Dropped asset is not a {}", AssetUtils::AssetTypeToString(expectedType));
                            }
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                if (handle != 0)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear"))
                        handle = 0;
                }

                ImGui::PopID();
            };

            ImGui::Separator();
            drawAssetSlot("Experience Curve", "##ProgressionXPCurve",
                          "Experience Curve (*.oloxpcurve)\0*.oloxpcurve\0All Files (*.*)\0*.*\0",
                          ".oloxpcurve", AssetType::ExperienceCurve, component.ExperienceCurveHandle);
            drawAssetSlot("Class Database", "##ProgressionClassDb",
                          "Character Class Database (*.olocharclass)\0*.olocharclass\0All Files (*.*)\0*.*\0",
                          ".olocharclass", AssetType::CharacterClassDatabase, component.ClassDatabaseHandle);
            drawAssetSlot("Skill Tree", "##ProgressionSkillTree",
                          "Skill Tree (*.oloskilltree)\0*.oloskilltree\0All Files (*.*)\0*.*\0",
                          ".oloskilltree", AssetType::SkillTreeDatabase, component.SkillTreeHandle);

            // --- Attribute point spending ---
            ImGui::Separator();
            if (entity.HasComponent<AbilityComponent>())
            {
                ImGui::Text("Attributes (unspent points: %d)", component.AttributePoints);
                auto& abilityComponent = entity.GetComponent<AbilityComponent>();
                auto attrNames = abilityComponent.Attributes.GetAttributeNames();
                std::sort(attrNames.begin(), attrNames.end());
                for (auto const& name : attrNames)
                {
                    f32 const currentVal = abilityComponent.Attributes.GetCurrentValue(name);
                    i32 allocated = 0;
                    if (auto it = component.AllocatedPoints.find(name); it != component.AllocatedPoints.end())
                        allocated = it->second;

                    ImGui::Text("%s", name.c_str());
                    ImGui::SameLine(140.0f);
                    ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "%.1f", currentVal);
                    ImGui::SameLine(200.0f);
                    ImGui::Text("(+%d)", allocated);
                    ImGui::SameLine();
                    if (std::string plusLabel = "+##attr_" + name; ImGui::SmallButton(plusLabel.c_str()))
                    {
                        ProgressionSystem::SpendAttributePoint(scene.get(), entity, name);
                    }
                    ImGui::SameLine();
                    if (std::string minusLabel = "-##attr_" + name; ImGui::SmallButton(minusLabel.c_str()))
                    {
                        ProgressionSystem::RefundAttributePoint(scene.get(), entity, name);
                    }
                }
            }
            else
            {
                ImGui::TextDisabled("Add a Gameplay Ability component to spend attribute points.");
            }

            if (ImGui::Button("Respec Attributes"))
            {
                i32 const refunded = ProgressionSystem::RespecAttributes(scene.get(), entity);
                if (refunded > 0)
                    OLO_CORE_INFO("Progression inspector: refunded {} attribute point(s)", refunded);
            }
            ImGui::SameLine();
            if (ImGui::Button("Respec Skills"))
            {
                i32 const refunded = ProgressionSystem::RespecSkills(scene.get(), entity);
                if (refunded > 0)
                    OLO_CORE_INFO("Progression inspector: refunded {} skill point(s)", refunded);
            }

            // --- Unlocked skill nodes (read-only) ---
            if (!component.UnlockedNodes.empty())
            {
                ImGui::Separator();
                ImGui::Text("Unlocked Nodes (%d):", static_cast<int>(component.UnlockedNodes.size()));
                std::vector<std::string> sortedNodes(component.UnlockedNodes.begin(), component.UnlockedNodes.end());
                std::sort(sortedNodes.begin(), sortedNodes.end());
                for (auto const& nodeId : sortedNodes)
                {
                    ImGui::BulletText("%s", nodeId.c_str());
                }
            }

            // --- Skill tree editor hook ---
            ImGui::Separator();
            ImGui::BeginDisabled(component.SkillTreeHandle == 0);
            if (ImGui::Button("Edit Skill Tree") && m_OpenSkillTreeEditor)
            {
                m_OpenSkillTreeEditor(component.SkillTreeHandle);
            }
            ImGui::EndDisabled();
            if (component.SkillTreeHandle == 0)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("Assign a Skill Tree asset first.");
            } });

        DrawComponent<IKTargetComponent>("IK Target", entity, [this](auto& component)
                                         {
                ImGui::SeparatorText("Aim IK");
                ImGui::Checkbox("Aim Enabled", &component.AimIKEnabled);
                if (component.AimIKEnabled)
                {
                    if (auto aimBone = static_cast<int>(component.AimBoneIndex); ImGui::DragInt("Aim Bone Index", &aimBone, 1.0f, 0, 512))
                        component.AimBoneIndex = static_cast<u32>(aimBone);
                    ImGui::DragFloat3("Aim Target", glm::value_ptr(component.AimTarget), 0.1f);
                    ImGui::DragFloat3("Aim Axis", glm::value_ptr(component.AimAxis), 0.01f);
                    ImGui::DragFloat3("Aim Offset", glm::value_ptr(component.AimOffset), 0.01f);
                    ImGui::DragFloat3("Aim Pole Vector", glm::value_ptr(component.AimPoleVector), 0.01f);
                    if (auto aimLen = static_cast<int>(component.AimChainLength); ImGui::DragInt("Aim Chain Length", &aimLen, 1.0f, 1, 64))
                        component.AimChainLength = static_cast<u32>(aimLen);
                    ImGui::DragFloat("Aim Chain Factor", &component.AimChainFactor, 0.01f, 0.0f, 1.0f);
                    ImGui::DragFloat("Aim Weight", &component.AimWeight, 0.01f, 0.0f, 1.0f);

                    DrawEntityReferenceField("Aim Target Entity", "AimTarget", component.AimTargetEntity);
                }

                ImGui::SeparatorText("Limb IK");
                ImGui::Checkbox("Limb Enabled", &component.LimbIKEnabled);
                if (component.LimbIKEnabled)
                {
                    if (auto limbBone = static_cast<int>(component.LimbBoneIndex); ImGui::DragInt("Limb Bone Index", &limbBone, 1.0f, 0, 512))
                        component.LimbBoneIndex = static_cast<u32>(limbBone);
                    ImGui::DragFloat3("Limb Target", glm::value_ptr(component.LimbTarget), 0.1f);
                    if (auto limbLen = static_cast<int>(component.LimbChainLength); ImGui::DragInt("Limb Chain Length", &limbLen, 1.0f, 1, 64))
                        component.LimbChainLength = static_cast<u32>(limbLen);
                    ImGui::DragFloat("Limb Weight", &component.LimbWeight, 0.01f, 0.0f, 1.0f);

                    DrawEntityReferenceField("Limb Target Entity", "LimbTarget", component.LimbTargetEntity);
                }

                ImGui::SeparatorText("Chain IK (FABRIK)");
                ImGui::Checkbox("Chain Enabled", &component.ChainIKEnabled);
                if (component.ChainIKEnabled)
                {
                    if (auto chainBone = static_cast<int>(component.ChainBoneIndex); ImGui::DragInt("Chain Bone Index", &chainBone, 1.0f, 0, 512))
                        component.ChainBoneIndex = static_cast<u32>(chainBone);
                    ImGui::DragFloat3("Chain Target", glm::value_ptr(component.ChainTarget), 0.1f);
                    ImGui::DragFloat3("Chain Pole Vector", glm::value_ptr(component.ChainPoleVector), 0.1f);
                    if (auto chainLen = static_cast<int>(component.ChainLength); ImGui::DragInt("Chain Length", &chainLen, 1.0f, 2, 64))
                        component.ChainLength = static_cast<u32>(std::max(chainLen, 2));
                    if (auto chainIter = static_cast<int>(component.ChainIterations); ImGui::DragInt("Chain Iterations", &chainIter, 1.0f, 1, 128))
                        component.ChainIterations = static_cast<u32>(std::max(chainIter, 1));
                    ImGui::DragFloat("Chain Tolerance", &component.ChainTolerance, 0.001f, 0.0f, 10.0f, "%.4f");
                    ImGui::DragFloat("Chain Weight", &component.ChainWeight, 0.01f, 0.0f, 1.0f);

                    DrawEntityReferenceField("Chain Target Entity", "ChainTarget", component.ChainTargetEntity);
                } });

        DrawComponent<LocomotionComponent>("Locomotion Controller", entity, [](auto& component)
                                           {
                ImGui::Checkbox("Enabled", &component.Enabled);
                if (component.Enabled)
                {
                    ImGui::SeparatorText("Parameters");
                    ImGui::InputText("Speed Param", &component.SpeedParameter);
                    ImGui::InputText("Move X Param", &component.DirectionXParameter);
                    ImGui::InputText("Move Y Param", &component.DirectionYParameter);
                    ImGui::InputText("Gait Param", &component.GaitParameter);
                    ImGui::InputText("Turn Param", &component.TurnParameter);

                    ImGui::SeparatorText("Velocity Source");
                    ImGui::Checkbox("Use Desired Velocity", &component.UseDesiredVelocity);
                    ImGui::SetItemTooltip("On: gameplay code steers via desiredVelocity (root-motion workflow). Off: velocity is measured from the character controller / transform.");

                    ImGui::SeparatorText("Gait Hysteresis");
                    ImGui::DragFloat("Walk Enter", &component.WalkEnterSpeed, 0.01f, 0.0f, 100.0f);
                    ImGui::DragFloat("Walk Exit", &component.WalkExitSpeed, 0.01f, 0.0f, 100.0f);
                    ImGui::DragFloat("Run Enter", &component.RunEnterSpeed, 0.01f, 0.0f, 100.0f);
                    ImGui::DragFloat("Run Exit", &component.RunExitSpeed, 0.01f, 0.0f, 100.0f);
                    ImGui::DragFloat("Speed Smoothing", &component.SpeedSmoothing, 0.1f, 0.0f, 100.0f);
                    ImGui::DragFloat("Direction Ref Speed", &component.DirectionReferenceSpeed, 0.05f, 0.01f, 100.0f);

                    ImGui::SeparatorText("Stride Warp");
                    ImGui::Checkbox("Stride Warp", &component.StrideWarp);
                    if (component.StrideWarp)
                    {
                        ImGui::DragFloat("Walk Clip Speed", &component.WalkClipSpeed, 0.05f, 0.0f, 100.0f);
                        ImGui::DragFloat("Run Clip Speed", &component.RunClipSpeed, 0.05f, 0.0f, 100.0f);
                        ImGui::DragFloat("Max Stride Scale", &component.MaxStrideScale, 0.01f, 1.0f, 4.0f);
                    }
                } });

        DrawComponent<FootIKComponent>("Foot IK (Ground Adaptation)", entity, [this](auto& component)
                                       {
                ImGui::Checkbox("Enabled", &component.Enabled);
                if (component.Enabled)
                {
                    ImGui::SeparatorText("Feet");
                    if (auto left = static_cast<int>(component.LeftFootBone); ImGui::DragInt("Left Foot Bone", &left, 1.0f, 0, 512))
                        component.LeftFootBone = static_cast<u32>(left);
                    if (auto right = static_cast<int>(component.RightFootBone); ImGui::DragInt("Right Foot Bone", &right, 1.0f, 0, 512))
                        component.RightFootBone = static_cast<u32>(right);
                    if (auto chain = static_cast<int>(component.ChainLength); ImGui::DragInt("Chain Length", &chain, 1.0f, 2, 8))
                        component.ChainLength = static_cast<u32>(std::max(chain, 2));
                    ImGui::DragFloat("Foot Height", &component.FootHeight, 0.005f, 0.0f, 1.0f);
                    ImGui::DragFloat("Raycast Up", &component.RaycastUp, 0.01f, 0.0f, 10.0f);
                    ImGui::DragFloat("Raycast Down", &component.RaycastDown, 0.01f, 0.0f, 10.0f);
                    ImGui::DragFloat("Weight", &component.Weight, 0.01f, 0.0f, 1.0f);

                    ImGui::SeparatorText("Pelvis");
                    ImGui::Checkbox("Adjust Pelvis", &component.AdjustPelvis);
                    if (component.AdjustPelvis)
                    {
                        if (auto pelvis = static_cast<int>(component.PelvisBone); ImGui::DragInt("Pelvis Bone", &pelvis, 1.0f, 0, 512))
                            component.PelvisBone = static_cast<u32>(pelvis);
                        ImGui::DragFloat("Max Pelvis Drop", &component.MaxPelvisDrop, 0.01f, 0.0f, 2.0f);
                        ImGui::DragFloat("Pelvis Lerp Speed", &component.PelvisLerpSpeed, 0.1f, 0.0f, 100.0f);
                    }

                    ImGui::SeparatorText("Foot Plant");
                    ImGui::Checkbox("Foot Lock", &component.FootLock);
                    if (component.FootLock)
                    {
                        ImGui::DragFloat("Plant Velocity Threshold", &component.PlantVelocityThreshold, 0.01f, 0.0f, 10.0f);
                        ImGui::DragFloat("Plant Lift Threshold", &component.PlantLiftThreshold, 0.005f, 0.0f, 1.0f);
                        ImGui::DragFloat("Unlock Blend Time", &component.UnlockBlendTime, 0.01f, 0.01f, 2.0f);
                    }

                    ImGui::SeparatorText("Slope");
                    ImGui::Checkbox("Align Foot To Slope", &component.AlignFootToSlope);
                    if (component.AlignFootToSlope)
                    {
                        ImGui::DragFloat("Max Slope Angle", &component.MaxSlopeAngle, 0.5f, 0.0f, 90.0f);
                        ImGui::Checkbox("Toe Roll", &component.EnableToeRoll);
                        if (component.EnableToeRoll)
                        {
                            if (auto lt = static_cast<int>(component.LeftToeBone); ImGui::DragInt("Left Toe Bone", &lt, 1.0f, 0, 512))
                                component.LeftToeBone = static_cast<u32>(lt);
                            if (auto rt = static_cast<int>(component.RightToeBone); ImGui::DragInt("Right Toe Bone", &rt, 1.0f, 0, 512))
                                component.RightToeBone = static_cast<u32>(rt);
                        }
                    }

                    ImGui::SeparatorText("Hands");
                    ImGui::Checkbox("Left Hand", &component.LeftHandEnabled);
                    if (component.LeftHandEnabled)
                    {
                        if (auto lh = static_cast<int>(component.LeftHandBone); ImGui::DragInt("Left Hand Bone", &lh, 1.0f, 0, 512))
                            component.LeftHandBone = static_cast<u32>(lh);
                        ImGui::DragFloat3("Left Hand Target", glm::value_ptr(component.LeftHandTarget), 0.1f);
                        DrawEntityReferenceField("Left Hand Target Entity", "FootIKLeftHand", component.LeftHandTargetEntity);
                    }
                    ImGui::Checkbox("Right Hand", &component.RightHandEnabled);
                    if (component.RightHandEnabled)
                    {
                        if (auto rh = static_cast<int>(component.RightHandBone); ImGui::DragInt("Right Hand Bone", &rh, 1.0f, 0, 512))
                            component.RightHandBone = static_cast<u32>(rh);
                        ImGui::DragFloat3("Right Hand Target", glm::value_ptr(component.RightHandTarget), 0.1f);
                        DrawEntityReferenceField("Right Hand Target Entity", "FootIKRightHand", component.RightHandTargetEntity);
                    }
                    if (auto handChain = static_cast<int>(component.HandChainLength); ImGui::DragInt("Hand Chain Length", &handChain, 1.0f, 2, 8))
                        component.HandChainLength = static_cast<u32>(std::max(handChain, 2));
                    ImGui::DragFloat("Hand Weight", &component.HandWeight, 0.01f, 0.0f, 1.0f);
                } });

        DrawComponent<RetargetingComponent>("Animation Retargeting", entity, [this, entity](auto& component)
                                            {
                ImGui::Checkbox("Enabled", &component.Enabled);

                // Source rig + clips: a scene entity (takes precedence) or a model file.
                DrawEntityReferenceField("Source Entity", "RetargetSourceEntity", component.m_SourceEntity);
                ImGui::InputText("Source Model", &component.m_SourcePath);
                if (ImGui::BeginDragDropTarget())
                {
                    if (ImGuiPayload const* const payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_MODEL"))
                    {
                        component.m_SourcePath = PathFromUtf8Payload(*payload).string();
                    }
                    ImGui::EndDragDropTarget();
                }

                ImGui::Checkbox("Humanoid Role Mapping", &component.UseHumanoidRoles);
                ImGui::SetItemTooltip("Map bones by anatomical role (AutoDetect + overrides below), falling back to name matching. Off = name matching only.");
                ImGui::Checkbox("Per-Bone Translation", &component.PerBoneTranslation);
                ImGui::SetItemTooltip("Transfer non-root translation animation scaled by each bone's length ratio.");
                ImGui::Checkbox("Transfer Root Translation", &component.TransferRootTranslation);
                ImGui::DragFloat("Root Translation Scale", &component.RootTranslationScale, 0.01f, 0.0f, 1000.0f, "%.3f");
                ImGui::SetItemTooltip("Scale for the transferred root translation. 0 = derive automatically from the two rigs' bind-pose extents.");

                // Hand corrections for THIS entity's rig: shows what AutoDetect
                // assigned each bone and lets a mis-detection be overridden. The
                // retargeting system rebakes automatically when settings change;
                // preview by playing a baked clip in the Animation panel (the
                // bake also runs in edit mode).
                if (component.UseHumanoidRoles && entity.HasComponent<SkeletonComponent>())
                {
                    if (const auto& skeleton = entity.GetComponent<SkeletonComponent>().m_Skeleton;
                        skeleton && ImGui::TreeNode("Target Role Assignments"))
                    {
                        if (m_CachedRoleSkeleton != skeleton.get())
                        {
                            m_CachedRoleMap = Animation::HumanoidBoneMap::AutoDetect(*skeleton);
                            m_CachedRoleSkeleton = skeleton.get();
                        }
                        const Animation::HumanoidBoneMap& detected = m_CachedRoleMap;
                        const auto boneCount = skeleton->m_BoneNames.size();
                        for (sizet i = 0; i < boneCount; ++i)
                        {
                            const std::string& boneName = skeleton->m_BoneNames[i];
                            ImGui::PushID(static_cast<int>(i));

                            // Effective role: explicit override wins over detection.
                            const auto overrideIt = component.m_TargetRoleOverrides.find(boneName);
                            const bool hasOverride = overrideIt != component.m_TargetRoleOverrides.end();
                            const Animation::HumanoidBone detectedRole = detected.GetRole(static_cast<int>(i));
                            const i32 effectiveRole = hasOverride ? overrideIt->second : static_cast<i32>(detectedRole);

                            std::string label = (effectiveRole >= 0 && effectiveRole < static_cast<i32>(Animation::HumanoidBoneCount))
                                                    ? std::string(Animation::ToString(static_cast<Animation::HumanoidBone>(effectiveRole)))
                                                    : std::string("(none)");
                            if (hasOverride)
                                label += " *"; // hand-corrected
                            if (ImGui::BeginCombo(boneName.c_str(), label.c_str()))
                            {
                                if (ImGui::Selectable("(auto)", !hasOverride))
                                    component.m_TargetRoleOverrides.erase(boneName);
                                if (ImGui::Selectable("(none)", hasOverride && overrideIt->second < 0))
                                    component.m_TargetRoleOverrides[boneName] = -1;
                                for (sizet role = 0; role < Animation::HumanoidBoneCount; ++role)
                                {
                                    const bool selected = hasOverride && overrideIt->second == static_cast<i32>(role);
                                    if (ImGui::Selectable(std::string(Animation::ToString(static_cast<Animation::HumanoidBone>(role))).c_str(), selected))
                                        component.m_TargetRoleOverrides[boneName] = static_cast<i32>(role);
                                }
                                ImGui::EndCombo();
                            }
                            ImGui::PopID();
                        }
                        ImGui::TreePop();
                    }
                } });

        DrawComponent<SpringBoneComponent>("Spring Bones", entity, [](auto& component)
                                           {
                ImGui::Checkbox("Enabled", &component.Enabled);
                if (component.Enabled)
                {
                    if (auto endBone = static_cast<int>(component.EndBoneIndex); ImGui::DragInt("End Bone Index", &endBone, 1.0f, 0, 512))
                        component.EndBoneIndex = static_cast<u32>(endBone);
                    if (auto chainLen = static_cast<int>(component.ChainLength); ImGui::DragInt("Chain Length", &chainLen, 1.0f, 2, 64))
                        component.ChainLength = static_cast<u32>(std::max(chainLen, 2));
                    ImGui::DragFloat("Stiffness", &component.Stiffness, 1.0f, 0.0f, 1000.0f);
                    ImGui::DragFloat("Damping", &component.Damping, 0.1f, 0.0f, 100.0f);
                    ImGui::DragFloat3("Gravity", glm::value_ptr(component.Gravity), 0.1f);
                    ImGui::DragFloat("Weight", &component.Weight, 0.01f, 0.0f, 1.0f);
                } });

        DrawComponent<NoiseAnimationComponent>("Noise Animator", entity, [](auto& component)
                                               {
                ImGui::Checkbox("Enabled", &component.Enabled);
                if (component.Enabled)
                {
                    if (auto endBone = static_cast<int>(component.EndBoneIndex); ImGui::DragInt("End Bone Index", &endBone, 1.0f, 0, 512))
                        component.EndBoneIndex = static_cast<u32>(std::max(endBone, 0));
                    if (auto chainLen = static_cast<int>(component.ChainLength); ImGui::DragInt("Chain Length", &chainLen, 1.0f, 1, 64))
                        component.ChainLength = static_cast<u32>(std::max(chainLen, 1));
                    ImGui::DragFloat("Frequency", &component.Frequency, 0.05f, 0.0f, 100.0f);
                    ImGui::DragFloat3("Rotation Amplitude", glm::value_ptr(component.RotationAmplitude), 0.01f, 0.0f, 6.2832f);
                    ImGui::DragFloat3("Translation Amplitude", glm::value_ptr(component.TranslationAmplitude), 0.01f);
                    if (auto octaves = static_cast<int>(component.Octaves); ImGui::DragInt("Octaves", &octaves, 1.0f, 1, 8))
                        component.Octaves = static_cast<u32>(std::clamp(octaves, 1, 8));
                    ImGui::DragFloat("Lacunarity", &component.Lacunarity, 0.05f, 1.0f, 8.0f);
                    ImGui::DragFloat("Gain", &component.Gain, 0.01f, 0.0f, 1.0f);
                    if (auto seed = static_cast<int>(component.Seed); ImGui::DragInt("Seed", &seed, 1.0f, 0, 100000))
                        component.Seed = static_cast<u32>(std::max(seed, 0));
                    ImGui::DragFloat("Weight", &component.Weight, 0.01f, 0.0f, 1.0f);
                } });

        // The open project's native game module (issue #1731). Its component types
        // are not visible here, so they are drawn from the field tables it registered.
        GameModuleInspector::DrawComponents(entity, m_Context, m_CommandHistory);
    }

    template<typename T>
    void SceneHierarchyPanel::DisplayAddComponentEntry(const std::string& entryName)
    {
        if ((!m_SelectionContext.HasComponent<T>()) && ImGui::MenuItem(entryName.c_str()))
        {
            if (m_CommandHistory)
            {
                m_CommandHistory->Execute(std::make_unique<AddComponentCommand<T>>(
                    m_Context, m_SelectionContext.GetUUID()));
            }
            else
            {
                m_SelectionContext.AddComponent<T>();
            }
            ImGui::CloseCurrentPopup();
        }
    }
} // namespace OloEngine
