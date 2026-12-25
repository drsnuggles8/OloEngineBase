# UI System Guide

OloEngine includes an ECS-based UI system for building screen-space user interfaces. UI elements are standard entities with specialized components, rendered as an overlay on top of both 2D and 3D scenes.

## Quick Start (Editor)

1. **Right-click** in the Scene Hierarchy panel → **Create UI** → pick a widget (e.g. "Button")
2. A **UI Canvas** is automatically created if one doesn't exist, and the widget is parented under it
3. The widget appears immediately in the editor viewport — no need to enter Play mode
4. Select the widget in the hierarchy to edit its properties (colors, text, size, anchors, etc.) in the **Properties** panel

## Architecture Overview

```
UICanvasComponent          ← Root: defines render mode, sort order, reference resolution
  └─ Entity + UIRectTransformComponent + [Widget Component]
       └─ Nested children (also with UIRectTransformComponent)
```

During Play the UI runs after scripts. Edit and Simulate preview layout, clipping and themes
without applying bindings or dispatching input. Saving preserves authored text, progress,
content sizes and scroll positions even when a runtime source is unavailable.

1. **Layout** (`UILayoutSystem::ResolveLayout`) — walks the canvas hierarchy and resolves anchor-based `UIRectTransformComponent` values into pixel-space `UIResolvedRectComponent`
2. **Data** (`UIDataLayer::Update`) reads the published view or the script instance. Visible row counts use the resolved viewport.
3. **Input and navigation** process the current frame's wheel, pointer and keyboard events. Moving the window refills newly visible slots before drawing.
4. **Rendering** draws the widgets through `Renderer2D` and places the active tooltip over them. See [management screens](#management-screens).


## Entity Structure

A minimal visible UI element requires **three things**:

| Component | Purpose |
|---|---|
| `UICanvasComponent` | Marks the root of a UI hierarchy (one per canvas) |
| `UIRectTransformComponent` | Anchor-based positioning and sizing (on every UI entity including the canvas) |
| A widget component (e.g. `UIPanelComponent`) | Determines what is drawn |

The canvas entity must be the **parent** of widget entities via `RelationshipComponent`. The "Create UI" menu in the editor handles this automatically.

## Components Reference

### Layout & Structure

**UICanvasComponent** — Root container for UI elements.
- `m_RenderMode` — `ScreenSpaceOverlay` (default) or `WorldSpace`
- `m_ScaleMode` — `ConstantPixelSize` or `ScaleWithScreenSize`
  - `ConstantPixelSize`: sizes, offsets and font sizes are screen pixels.
  - `ScaleWithScreenSize`: sizes, offsets and font sizes are reference units. The scale is
    `min(viewport / m_ReferenceResolution)`, so the shorter axis matches the reference. The canvas
    still covers the whole viewport, and edge anchors reach the screen edges at any aspect ratio.
    Every resolved rect is multiplied by the scale, and `UIResolvedRectComponent::m_Scale` carries
    it to the renderer and input system for text, input-field, dropdown and scroll-view metrics
    (scroll position and content size stay in canvas units). A HUD authored
    at 1280×720 is 1.5× at 1080p and 2× at 1440p (`UICanvasScaleTest`).
  - A canvas nested under another canvas is laid out and scaled by its own pass only, in its own
    scale mode, against the viewport: its parent's layout, grid and scale skip it, and it takes no
    grid cell. One exception: when a world-anchored widget contains it, the anchor pass still moves
    the nested canvas and its subtree with that widget.
- `m_SortOrder` — Drawing order between canvases (higher = on top)
- Inside a canvas, widgets draw in hierarchy order: a parent before its children, and siblings in
  their `RelationshipComponent` `Children` order (later = on top). Entity handles and UUIDs never
  decide it, so a YAML save or a `.scenebin` reload keeps it (#2077,
  `UILayoutSystem::CollectDrawOrder`). A nested canvas draws by its own sort order.
- `m_ReferenceResolution` — Design resolution for scale mode (default: 1920×1080)

**UIRectTransformComponent** — Anchor-based layout (similar to Unity's RectTransform).
- `m_AnchorMin` / `m_AnchorMax` — Normalized anchor points (0–1 range relative to parent)
- `m_AnchoredPosition` — Offset from the anchor center point
- `m_SizeDelta` — Width/height when anchors are collapsed (same point), or inset when stretched
- `m_Pivot` — Pivot point for rotation/scaling (0.5, 0.5 = center)
- `m_Rotation` — Rotation in radians
- `m_Scale` — Local scale multiplier

**UIGridLayoutComponent** — Auto-arranges children in a grid.
- `m_CellSize` — Size of each cell
- `m_Spacing` — Gap between cells
- `m_Padding` — Insets from container edges (left, right, top, bottom)
- `m_StartCorner` — `UpperLeft`, `UpperRight`, `LowerLeft`, `LowerRight`
- `m_StartAxis` — `Horizontal` (fill rows first) or `Vertical` (fill columns first)
- `m_ConstraintCount` — Fixed column/row count (0 = flexible based on container width)

### Visual Widgets

[Styled widgets and icon names](ui-shapes.md)

**UIPanelComponent** — Solid or textured background rectangle.
- `m_BackgroundColor`, `m_BackgroundTexture`

**UIImageComponent** — Displays a texture with optional 9-slice borders.
- `m_Texture`, `m_Color` (tint), `m_BorderInsets` (left, right, top, bottom for 9-slice)

A widget shows a picture upright and in the file's own colours, whether it is imported as sRGB (the usual setting)
or as linear: store a normal picture. The UI is drawn after the tone map, so its colours are display-encoded, and an
sRGB sample is encoded again before the widget's colour multiplies it. C++ that draws a texture itself uses
`UIRenderer::DrawRect` without texture coordinates for a file, and with `{0, 0}` to `{1, 1}` for pixels it
uploaded top row first, such as a video frame. `AllPaths/UIImageEvidenceTest` compares each case with the file.

**UITextComponent** — Renders text with font, color, and alignment.
- `m_Text`, `m_FontAsset`, `m_FontSize`, `m_Color`
- `m_Alignment` — `TopLeft`, `TopCenter`, ..., `BottomRight` (9 options)
- `m_Kerning`, `m_LineSpacing`
- `m_WordWrap` — break lines at the rect's width; [scripts can measure text](ui-shapes.md#text-that-wraps-and-measures)

**UIProgressBarComponent** — Non-interactive fill bar.
- `m_Value`, `m_MinValue`, `m_MaxValue`
- `m_FillMethod` — `Horizontal` or `Vertical`
- `m_BackgroundColor`, `m_FillColor`

### Interactive Widgets

All interactive widgets have an `m_Interactable` flag. Set to `false` to disable input.

**UIButtonComponent** — Clickable button with state-based coloring.
- `m_NormalColor`, `m_HoveredColor`, `m_PressedColor`, `m_DisabledColor`
- `m_State` — Runtime read-only: `Normal`, `Hovered`, `Pressed`, `Disabled`. From a resume
  (`Scene::SetPaused(false)`) until a simulation step has run and the mouse button has been up
  since the resume, in either order, every interactable button reads `Normal`
  (`Scene::HoldsUIButtons`; a frame under a `ScopedGameplayInputCapture` is no mouse-up). A script that reads a click as `Pressed` on one step and `Hovered` on
  the next never takes a release made while the scene was paused for a click, a press held through
  the resume needs a fresh press, and the `OnClick` delegates' last-frame snapshot forgets a
  `Pressed` at the resume.

**UISliderComponent** — Draggable value slider.
- `m_Value`, `m_MinValue`, `m_MaxValue`
- `m_Direction` — `LeftToRight`, `RightToLeft`, `TopToBottom`, `BottomToTop`
- `m_BackgroundColor`, `m_FillColor`, `m_HandleColor`

**UICheckboxComponent** — Toggle checkbox.
- `m_IsChecked`
- `m_UncheckedColor`, `m_CheckedColor`, `m_CheckmarkColor`

**UIToggleComponent** — On/off toggle switch.
- `m_IsOn`
- `m_OffColor`, `m_OnColor`, `m_KnobColor`

**UIInputFieldComponent** — Editable text input.
- `m_Text`, `m_Placeholder`, `m_FontAsset`, `m_FontSize`
- `m_TextColor`, `m_PlaceholderColor`, `m_BackgroundColor`
- `m_CharacterLimit` — 0 = no limit (counted in Unicode codepoints, not bytes)
- `m_IsFocused`, `m_CursorPosition` — runtime state (not serialized). When the field is focused, `UIInputSystem::ProcessInput` inserts typed characters at the cursor and handles Backspace/Delete, Left/Right, Home/End. `m_CursorPosition` is a **byte offset** into the UTF-8 `m_Text`; the system keeps it on codepoint boundaries so edits never split a multi-byte character. The runtime gathers typed characters from `Input::GetTypedCharacters()` and edit keys via `Input::IsKeyJustPressed` (edge-triggered, so editing keys do not auto-repeat).

**UIDropdownComponent** — Selection from a list of options.
- `m_Options` — Vector of `UIDropdownOption` (each has `m_Label`)
- `m_SelectedIndex`
- `m_BackgroundColor`, `m_HighlightColor`, `m_TextColor`
- `m_FontAsset`, `m_FontSize`, `m_ItemHeight`

**UIScrollViewComponent** — Scrollable content container.
- `m_ScrollPosition`, `m_ContentSize`
- Everything under it is cut off at its edges, for drawing and for the pointer; an open dropdown list
  too, and a field scrolled out of view closes its list. Its children take its
  scroll position off their own. A script tells its `StrategyCamera` with `Allow(..., wheel: false)` that
  a panel scrolls under the pointer, so the wheel does not zoom the camera too.
- `m_ScrollDirection` — `Vertical`, `Horizontal`, `Both`
- `m_ScrollSpeed`
- `m_ShowHorizontalScrollbar`, `m_ShowVerticalScrollbar`
- `m_ScrollbarColor`, `m_ScrollbarTrackColor`

## The game's own mouse pointer

`GamePointer` ([GamePointer.h](../../OloEngine/src/OloEngine/Core/GamePointer.h)) makes system cursors from the
game's pictures, so the pointer never lags behind the hand. A game registers how many shapes it has and
a function that draws one at a given scale (`SetPictures`); the engine asks for the window's display
scaling, so draw from shapes and not from one bitmap. C# and Lua pick a shape with `Input.ShowPointer(n)`.
A drag that turns something calls `Input::HoldPointer`: the pointer is hidden and, for everybody else,
rests at that place until `LetPointerGo`.
Over an ImGui window, the editor's panels included, ImGui keeps its own pointer. KESTREL's shapes:
[kestrel-game-ui.md](kestrel-game-ui.md#the-mouse-pointer).

## Management screens

Add **UI Data** to a rect to [bind a value](ui-system-details.md#bind-a-value),
[recycle rows or draw charts](ui-system-details.md#recycle-rows-and-draw-history),
or [apply a theme and tooltip](ui-system-details.md#theme-and-tooltip).
[Run the example project](ui-system-details.md#reproduce-the-fixture) to try all three.

## Scripting API

### C# (Mono)

All UI components are accessible from C# scripts. Each component class extends `Component` and provides property accessors:

```csharp
// Get a reference to a UI slider on this entity
var slider = GetComponent<UISliderComponent>();

// Read and write the value
float current = slider.Value;
slider.Value = 0.75f;
slider.MinValue = 0.0f;
slider.MaxValue = 1.0f;

// Check a toggle
var toggle = GetComponent<UIToggleComponent>();
if (toggle.IsOn) { /* ... */ }

// Change button colors
var button = GetComponent<UIButtonComponent>();
button.NormalColor = new Vector4(0.2f, 0.5f, 1.0f, 1.0f);

// Read button state (0=Normal, 1=Hovered, 2=Pressed, 3=Disabled)
int state = button.State;

// Update UI text
var text = GetComponent<UITextComponent>();
text.Text = $"Score: {score}";
text.FontSize = 32.0f;

// Move a widget
var rect = GetComponent<UIRectTransformComponent>();
rect.AnchoredPosition = new Vector2(100.0f, 50.0f);
rect.SizeDelta = new Vector2(200.0f, 40.0f);
```

Available C# component classes: `UICanvasComponent`, `UIRectTransformComponent`, `UIImageComponent`, `UIPanelComponent`, `UITextComponent`, `UIButtonComponent`, `UISliderComponent`, `UICheckboxComponent`, `UIProgressBarComponent`, `UIInputFieldComponent`, `UIScrollViewComponent`, `UIDropdownComponent`, `UIGridLayoutComponent`, `UIToggleComponent`.

### Lua (Sol2)

UI component types are registered as Sol2 usertypes with direct member access:

```lua
-- Access component members directly
local slider = entity:GetComponent("UISliderComponent")
slider.value = 0.5
slider.minValue = 0.0
slider.maxValue = 1.0

local toggle = entity:GetComponent("UIToggleComponent")
toggle.isOn = true

local text = entity:GetComponent("UITextComponent")
text.text = "Hello World"
text.fontSize = 24.0
text.color = vec4.new(1.0, 0.8, 0.0, 1.0)
```

Lua property names use camelCase (matching the C++ member names without the `m_` prefix).

## Manual Setup (Without the Create UI Menu)

If you prefer to assemble UI entities manually:

1. Create an entity, add `UICanvasComponent` and `UIRectTransformComponent`
2. Create a child entity, add `UIRectTransformComponent`
3. Set the child's parent to the canvas entity (via `Entity::SetParent()` in code, or drag in the hierarchy)
4. Add a widget component to the child (e.g. `UIButtonComponent`)
5. Configure the `UIRectTransformComponent` anchors and size to position the widget

## Serialization

All UI components are fully serialized to YAML scene files. Textures and fonts are saved by file path and reloaded on scene load. Runtime-only state (button state, slider dragging, dropdown open state, etc.) is not serialized.
