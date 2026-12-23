#include "OloEnginePCH.h"
#include "UILayoutSystem.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Containers/Array.h"

#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <utility>

namespace OloEngine
{
    // Recursively offset all descendant UIResolvedRectComponents by a delta.
    // Used after a world-anchor override repositions a parent.
    static void OffsetSubtree(Scene& scene, entt::entity entity, const glm::vec2& delta)
    {
        Entity ent{ entity, &scene };
        if (!ent.HasComponent<RelationshipComponent>())
        {
            return;
        }

        for (const UUID childUUID : ent.GetComponent<RelationshipComponent>().m_Children)
        {
            auto childOpt = scene.TryGetEntityWithUUID(childUUID);
            if (!childOpt)
            {
                continue;
            }

            if (Entity childEnt{ static_cast<entt::entity>(*childOpt), &scene }; childEnt.HasComponent<UIResolvedRectComponent>())
            {
                childEnt.GetComponent<UIResolvedRectComponent>().m_Position += delta;
            }

            OffsetSubtree(scene, static_cast<entt::entity>(*childOpt), delta);
        }
    }

    // Convert a subtree resolved in canvas units to pixels: multiply every resolved
    // rect by the canvas scale and record it so widgets scale their own metrics.
    static void ScaleSubtree(Scene& scene, entt::entity entity, f32 scale)
    {
        Entity ent{ entity, &scene };
        if (ent.HasComponent<UIResolvedRectComponent>())
        {
            auto& resolved = ent.GetComponent<UIResolvedRectComponent>();
            resolved.m_Position *= scale;
            resolved.m_Size *= scale;
            resolved.m_Scale = scale;
        }
        if (!ent.HasComponent<RelationshipComponent>())
        {
            return;
        }
        for (const UUID childUUID : ent.GetComponent<RelationshipComponent>().m_Children)
        {
            // A nested canvas is laid out and scaled by its own pass.
            if (auto childOpt = scene.TryGetEntityWithUUID(childUUID); childOpt && !childOpt->HasComponent<UICanvasComponent>())
            {
                ScaleSubtree(scene, static_cast<entt::entity>(*childOpt), scale);
            }
        }
    }

    static void ResolveRect(Scene& scene, entt::entity entity, const glm::vec2& parentPos, const glm::vec2& parentSize)
    {
        OLO_PROFILE_FUNCTION();
        // One view for both the membership test and the lookup. The reference
        // `get` returns points into the registry's component storage, not into
        // the view, so reading it through a temporary view was safe — but GCC 14
        // cannot tell and reports it as -Wdangling-reference on every nightly
        // build. A named view says what is meant and drops the warning.
        const auto rectTransforms = scene.GetAllEntitiesWith<UIRectTransformComponent>();
        if (!rectTransforms.contains(entity))
        {
            return;
        }

        const auto& rt = rectTransforms.get<UIRectTransformComponent>(entity);

        // Anchor-based layout resolution (Unity-style)
        const glm::vec2 anchorMinPos = parentPos + rt.m_AnchorMin * parentSize;
        const glm::vec2 anchorMaxPos = parentPos + rt.m_AnchorMax * parentSize;

        glm::vec2 resolvedSize;
        glm::vec2 resolvedPos;

        if (glm::abs(rt.m_AnchorMin.x - rt.m_AnchorMax.x) < 1e-5f &&
            glm::abs(rt.m_AnchorMin.y - rt.m_AnchorMax.y) < 1e-5f)
        {
            // Non-stretched: size comes from SizeDelta, pivot offsets from anchor point
            resolvedSize = rt.m_SizeDelta * rt.m_Scale;
            resolvedPos = anchorMinPos + rt.m_AnchoredPosition - rt.m_Pivot * resolvedSize;
        }
        else
        {
            // Stretched: Unity-style offset calculation.
            // offsetMin/offsetMax encode the inset from each anchor edge,
            // derived from AnchoredPosition + SizeDelta + Pivot.
            const glm::vec2 offsetMin = rt.m_AnchoredPosition - rt.m_SizeDelta * rt.m_Pivot;
            const glm::vec2 offsetMax = rt.m_AnchoredPosition + rt.m_SizeDelta * (glm::vec2(1.0f) - rt.m_Pivot);
            resolvedPos = anchorMinPos + offsetMin;
            const glm::vec2 resolvedMax = anchorMaxPos + offsetMax;
            const glm::vec2 unscaledSize = resolvedMax - resolvedPos;
            resolvedSize = unscaledSize * rt.m_Scale;
            // Scale around pivot, not min edge
            resolvedPos += (unscaledSize - resolvedSize) * rt.m_Pivot;
        }

        // Write transient resolved rect (add or replace to avoid assertion on duplicate)
        Entity ent{ entity, &scene };
        auto& resolved = ent.AddOrReplaceComponent<UIResolvedRectComponent>();
        resolved.m_Position = resolvedPos;
        resolved.m_Size = resolvedSize;

        // If this entity has a UIScrollViewComponent, offset all children by scroll position
        glm::vec2 childOffset{ 0.0f, 0.0f };
        if (ent.HasComponent<UIScrollViewComponent>())
        {
            const auto& scrollView = ent.GetComponent<UIScrollViewComponent>();
            childOffset = -scrollView.m_ScrollPosition;
        }

        // If this entity has a UIGridLayoutComponent, override child positions
        if (ent.HasComponent<UIGridLayoutComponent>() && ent.HasComponent<RelationshipComponent>())
        {
            const auto& grid = ent.GetComponent<UIGridLayoutComponent>();
            const auto& children = ent.GetComponent<RelationshipComponent>().m_Children;

            const f32 paddingLeft = grid.m_Padding.x;
            const f32 paddingTop = grid.m_Padding.z;
            const f32 availableWidth = resolvedSize.x - grid.m_Padding.x - grid.m_Padding.y;

            // Calculate columns
            i32 columns = grid.m_ConstraintCount;
            if (columns <= 0 && grid.m_StartAxis == UIGridLayoutAxis::Horizontal)
            {
                const f32 cellSpanX = grid.m_CellSize.x + grid.m_Spacing.x;
                columns = (cellSpanX > 0.0f)
                              ? glm::max(1, static_cast<i32>((availableWidth + grid.m_Spacing.x) / cellSpanX))
                              : 1;
            }
            else if (columns <= 0)
            {
                const f32 availableHeight = resolvedSize.y - grid.m_Padding.z - grid.m_Padding.w;
                const f32 cellSpanY = grid.m_CellSize.y + grid.m_Spacing.y;
                columns = (cellSpanY > 0.0f)
                              ? glm::max(1, static_cast<i32>((availableHeight + grid.m_Spacing.y) / cellSpanY))
                              : 1;
            }
            else
            {
                // No additional handling required.
            }

            // Cells go to laid-out children only: a nested canvas (resolved by its own
            // pass) or a missing child takes no cell and leaves no gap.
            i32 cell = 0;
            for (i32 i = 0; i < children.Num(); ++i)
            {
                auto childOpt = scene.TryGetEntityWithUUID(children[i]);
                if (!childOpt || childOpt->HasComponent<UICanvasComponent>())
                {
                    continue;
                }

                i32 row, col;
                if (grid.m_StartAxis == UIGridLayoutAxis::Horizontal)
                {
                    row = cell / columns;
                    col = cell % columns;
                }
                else
                {
                    col = cell / columns;
                    row = cell % columns;
                }
                ++cell;

                // Flip based on start corner
                f32 cellX = paddingLeft + static_cast<f32>(col) * (grid.m_CellSize.x + grid.m_Spacing.x);
                f32 cellY = paddingTop + static_cast<f32>(row) * (grid.m_CellSize.y + grid.m_Spacing.y);

                if (grid.m_StartCorner == UIGridLayoutStartCorner::UpperRight || grid.m_StartCorner == UIGridLayoutStartCorner::LowerRight)
                {
                    cellX = resolvedSize.x - grid.m_Padding.y - grid.m_CellSize.x - static_cast<f32>(col) * (grid.m_CellSize.x + grid.m_Spacing.x);
                }
                if (grid.m_StartCorner == UIGridLayoutStartCorner::LowerLeft || grid.m_StartCorner == UIGridLayoutStartCorner::LowerRight)
                {
                    cellY = resolvedSize.y - grid.m_Padding.w - grid.m_CellSize.y - static_cast<f32>(row) * (grid.m_CellSize.y + grid.m_Spacing.y);
                }

                // Directly write resolved rect for grid child (overriding normal anchor layout)
                Entity childEnt{ static_cast<entt::entity>(*childOpt), &scene };
                auto& childResolved = childEnt.AddOrReplaceComponent<UIResolvedRectComponent>();
                childResolved.m_Position = resolvedPos + glm::vec2{ cellX, cellY } + childOffset;
                childResolved.m_Size = grid.m_CellSize;

                // Recursively resolve grandchildren normally (they anchor relative to grid cell)
                if (childEnt.HasComponent<RelationshipComponent>())
                {
                    for (const UUID grandchild : childEnt.GetComponent<RelationshipComponent>().m_Children)
                    {
                        auto grandchildOpt = scene.TryGetEntityWithUUID(grandchild);
                        if (grandchildOpt && !grandchildOpt->HasComponent<UICanvasComponent>())
                        {
                            ResolveRect(scene, static_cast<entt::entity>(*grandchildOpt), childResolved.m_Position, childResolved.m_Size);
                        }
                    }
                }
            }
            return; // Children already handled by grid layout
        }

        // Recurse into children via RelationshipComponent
        if (ent.HasComponent<RelationshipComponent>())
        {
            const auto& children = ent.GetComponent<RelationshipComponent>().m_Children;
            for (const UUID childUUID : children)
            {
                auto childOpt = scene.TryGetEntityWithUUID(childUUID);
                // A nested canvas is resolved by its own pass, in its own scale mode.
                if (childOpt && !childOpt->HasComponent<UICanvasComponent>())
                {
                    ResolveRect(scene, static_cast<entt::entity>(*childOpt), resolvedPos + childOffset, resolvedSize);
                }
            }
        }
    }

    // Narrows what is visible of every widget under `entity` to the rect from `min` to `max`.
    static void ClipChildren(Scene& scene, entt::entity entity, const glm::vec2& min, const glm::vec2& max)
    {
        Entity ent{ entity, &scene };
        if (!ent.HasComponent<RelationshipComponent>())
        {
            return;
        }
        for (const UUID childUUID : ent.GetComponent<RelationshipComponent>().m_Children)
        {
            auto childOpt = scene.TryGetEntityWithUUID(childUUID);
            if (!childOpt || childOpt->HasComponent<UICanvasComponent>())
            {
                continue;
            }
            if (childOpt->HasComponent<UIResolvedRectComponent>())
            {
                auto& rect = childOpt->GetComponent<UIResolvedRectComponent>();
                rect.m_ViewMin = rect.m_InScrollView ? glm::max(rect.m_ViewMin, min) : min;
                rect.m_ViewMax = rect.m_InScrollView ? glm::min(rect.m_ViewMax, max) : max;
                rect.m_InScrollView = true;
                if (!rect.m_Clipped)
                {
                    rect.m_VisibleMin = rect.m_Position;
                    rect.m_VisibleMax = rect.m_Position + rect.m_Size;
                }
                // A widget the view shows whole, to a hundredth of a pixel, keeps drawing without a clip
                // of its own.
                constexpr f32 slack = 0.01f;
                rect.m_Clipped = rect.m_Clipped || glm::any(glm::greaterThan(min, rect.m_VisibleMin + slack)) ||
                                 glm::any(glm::lessThan(max, rect.m_VisibleMax - slack));
                rect.m_VisibleMin = glm::max(rect.m_VisibleMin, min);
                rect.m_VisibleMax = glm::min(rect.m_VisibleMax, max);
            }
            ClipChildren(scene, static_cast<entt::entity>(*childOpt), min, max);
        }
    }

    void UILayoutSystem::ResolveLayout(Scene& scene, u32 viewportWidth, u32 viewportHeight,
                                       const glm::mat4& cameraVP)
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("UILayoutSystem::ResolveLayout");
        const glm::vec2 viewport{ static_cast<f32>(viewportWidth), static_cast<f32>(viewportHeight) };

        // Clear stale resolved rects so removed UIRectTransformComponents don't linger
        {
            auto resolvedView = scene.GetAllEntitiesWith<UIResolvedRectComponent>();
            TArray<entt::entity> toRemove;
            for (const auto entity : resolvedView)
            {
                toRemove.Add(entity);
            }
            for (const auto entity : toRemove)
            {
                Entity ent{ entity, &scene };
                ent.RemoveComponent<UIResolvedRectComponent>();
            }
        }

        auto canvasView = scene.GetAllEntitiesWith<UICanvasComponent>();
        for (const auto entity : canvasView)
        {
            const auto& canvas = canvasView.get<UICanvasComponent>(entity);
            Entity canvasEntity{ entity, &scene };

            // ScaleWithScreenSize lays the canvas out in reference units across the
            // whole viewport (the shorter axis matches the reference resolution), then
            // scales every resolved rect to pixels. Content — sizes, offsets, font
            // sizes — therefore grows with the screen, and edge anchors still reach
            // the screen edges at any aspect ratio.
            f32 scaleFactor = 1.0f;
            if (canvas.m_RenderMode == UICanvasRenderMode::ScreenSpaceOverlay &&
                canvas.m_ScaleMode == UICanvasScaleMode::ScaleWithScreenSize)
            {
                if (const glm::vec2 reference = canvas.m_ReferenceResolution; reference.x > 0.0f && reference.y > 0.0f)
                {
                    const glm::vec2 scale = viewport / reference;
                    scaleFactor = glm::min(scale.x, scale.y);
                    if (!std::isfinite(scaleFactor) || scaleFactor <= 0.0f)
                    {
                        scaleFactor = 1.0f;
                    }
                }
            }
            const glm::vec2 canvasPos{ 0.0f, 0.0f };
            const glm::vec2 canvasSize = viewport / scaleFactor;

            // Resolve the canvas entity and its children via a single tree walk
            if (canvasEntity.HasComponent<UIRectTransformComponent>())
            {
                ResolveRect(scene, entity, canvasPos, canvasSize);
                ScaleSubtree(scene, entity, scaleFactor);
            }
            else if (canvasEntity.HasComponent<RelationshipComponent>())
            {
                // Canvas has no rect transform: resolve children directly
                const auto& children = canvasEntity.GetComponent<RelationshipComponent>().m_Children;
                for (const UUID childUUID : children)
                {
                    auto childOpt = scene.TryGetEntityWithUUID(childUUID);
                    // A nested canvas is resolved and scaled by its own pass.
                    if (childOpt && !childOpt->HasComponent<UICanvasComponent>())
                    {
                        ResolveRect(scene, static_cast<entt::entity>(*childOpt), canvasPos, canvasSize);
                        ScaleSubtree(scene, static_cast<entt::entity>(*childOpt), scaleFactor);
                    }
                }
            }
            else
            {
                // No additional handling required.
            }
        }

        // World-anchor override pass: project entities with UIWorldAnchorComponent
        // from world space to screen coordinates and center their resolved rect.
        auto anchorView = scene.GetAllEntitiesWith<UIWorldAnchorComponent, UIResolvedRectComponent>();
        for (const auto entity : anchorView)
        {
            const auto& anchor = anchorView.get<UIWorldAnchorComponent>(entity);
            auto& resolved = anchorView.get<UIResolvedRectComponent>(entity);

            // Find the target entity's world position
            auto targetOpt = scene.TryGetEntityWithUUID(anchor.m_TargetEntity);
            if (!targetOpt)
            {
                // Target entity was destroyed — hide this widget and its subtree
                const glm::vec2 oldPos = resolved.m_Position;
                resolved.m_Position = { -10000.0f, -10000.0f };
                OffsetSubtree(scene, entity, resolved.m_Position - oldPos);
                continue;
            }

            Entity targetEntity{ static_cast<entt::entity>(*targetOpt), &scene };
            if (!targetEntity.HasComponent<TransformComponent>())
            {
                // Target has no spatial data — hide this widget and its subtree
                const glm::vec2 oldPos = resolved.m_Position;
                resolved.m_Position = { -10000.0f, -10000.0f };
                OffsetSubtree(scene, entity, resolved.m_Position - oldPos);
                continue;
            }

            const glm::vec3 worldPos = scene.ComputeWorldPosition(targetEntity) + anchor.m_WorldOffset;

            // Project world position to clip space
            const glm::vec4 clipPos = cameraVP * glm::vec4(worldPos, 1.0f);
            if (clipPos.w <= 0.0f)
            {
                // Behind camera — hide by moving off screen
                const glm::vec2 oldPos = resolved.m_Position;
                resolved.m_Position = { -10000.0f, -10000.0f };
                OffsetSubtree(scene, entity, resolved.m_Position - oldPos);
                continue;
            }

            // Perspective divide \u2192 NDC [-1, 1]
            const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;

            // Cull if beyond the far plane or in front of the near plane
            if (ndc.z > 1.0f || ndc.z < -1.0f)
            {
                const glm::vec2 oldPos = resolved.m_Position;
                resolved.m_Position = { -10000.0f, -10000.0f };
                OffsetSubtree(scene, entity, resolved.m_Position - oldPos);
                continue;
            }

            // NDC → screen coordinates (Y-down: NDC y=+1 is screen top y=0)
            const f32 screenX = (ndc.x * 0.5f + 0.5f) * static_cast<f32>(viewportWidth);
            const f32 screenY = (1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<f32>(viewportHeight);

            // Center the resolved rect at the projected screen position
            const glm::vec2 oldPosition = resolved.m_Position;
            resolved.m_Position = { screenX - resolved.m_Size.x * 0.5f, screenY - resolved.m_Size.y };

            // Propagate the position change to any children already resolved
            // during the canvas tree walk
            const glm::vec2 delta = resolved.m_Position - oldPosition;
            OffsetSubtree(scene, entity, delta);
        }

        // Last, on the final pixel rects: what each scroll view shows of the widgets in it.
        for (const auto entity : scene.GetAllEntitiesWith<UIScrollViewComponent, UIResolvedRectComponent>())
        {
            const auto view = scene.GetAllEntitiesWith<UIResolvedRectComponent>().get<UIResolvedRectComponent>(entity);
            ClipChildren(scene, entity, view.m_Position, view.m_Position + view.m_Size);
        }
    }

    namespace
    {
        // Depth-first, parent first, children in RelationshipComponent order. A nested
        // canvas is drawn by its own entry in the canvas order, not inside its parent.
        // One flag per entity slot: a flat array, not a set, because this runs every frame.
        bool MarkVisited(TArray<u8>& visited, entt::entity entity)
        {
            const auto slot = static_cast<i32>(entt::to_entity(entity));
            if (slot >= visited.Num())
            {
                visited.AddZeroed(slot + 1 - visited.Num());
            }
            if (visited[slot] != 0)
            {
                return false;
            }
            visited[slot] = 1;
            return true;
        }

        bool WasVisited(const TArray<u8>& visited, entt::entity entity)
        {
            const auto slot = static_cast<i32>(entt::to_entity(entity));
            return slot < visited.Num() && visited[slot] != 0;
        }

        void AppendDrawSubtree(Scene& scene, entt::entity entity, TArray<entt::entity>& out, TArray<u8>& visited)
        {
            if (!MarkVisited(visited, entity))
            {
                return; // a malformed hierarchy with a cycle or a shared child
            }
            Entity ent{ entity, &scene };
            if (ent.HasComponent<UIResolvedRectComponent>())
            {
                out.Add(entity);
            }
            if (!ent.HasComponent<RelationshipComponent>())
            {
                return;
            }
            for (const UUID childUUID : ent.GetComponent<RelationshipComponent>().m_Children)
            {
                if (auto child = scene.TryGetEntityWithUUID(childUUID); child && !child->HasComponent<UICanvasComponent>())
                {
                    AppendDrawSubtree(scene, static_cast<entt::entity>(*child), out, visited);
                }
            }
        }
    } // namespace

    void UILayoutSystem::CollectDrawOrder(Scene& scene, TArray<entt::entity>& outOrder)
    {
        OLO_PROFILE_FUNCTION();
        outOrder.Empty();

        struct CanvasEntry
        {
            entt::entity Entity;
            i32 SortOrder;
            u64 ID;
        };
        TArray<CanvasEntry> canvases;
        auto canvasView = scene.GetAllEntitiesWith<UICanvasComponent>();
        for (const auto entity : canvasView)
        {
            Entity ent{ entity, &scene };
            const u64 id = ent.HasComponent<IDComponent>() ? static_cast<u64>(ent.GetComponent<IDComponent>().ID) : 0;
            canvases.Add({ entity, canvasView.get<UICanvasComponent>(entity).m_SortOrder, id });
        }
        std::ranges::sort(canvases, [](const CanvasEntry& a, const CanvasEntry& b)
                          {
                              if (a.SortOrder != b.SortOrder)
                                  return a.SortOrder < b.SortOrder;
                              return a.ID < b.ID; });

        TArray<u8> visited;
        for (const CanvasEntry& canvas : canvases)
        {
            AppendDrawSubtree(scene, canvas.Entity, outOrder, visited);
        }

        // A widget outside every canvas is never laid out this frame, but an earlier
        // layout may have left its resolved rect behind: keep drawing it, last.
        TArray<entt::entity> loose;
        for (const auto entity : scene.GetAllEntitiesWith<UIResolvedRectComponent>())
        {
            if (!WasVisited(visited, entity))
            {
                loose.Add(entity);
            }
        }
        std::ranges::sort(loose, [](entt::entity a, entt::entity b)
                          { return std::to_underlying(a) < std::to_underlying(b); });
        for (const auto entity : loose)
        {
            outOrder.Add(entity);
        }
    }
} // namespace OloEngine
