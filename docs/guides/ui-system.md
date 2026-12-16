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

**UIPanelComponent** — Solid or textured background rectangle.
- `m_BackgroundColor`, `m_BackgroundTexture`

**UIImageComponent** — Displays a texture with optional 9-slice borders.
- `m_Texture`, `m_Color` (tint), `m_BorderInsets` (left, right, top, bottom for 9-slice)

**UITextComponent** — Renders text with font, color, and alignment.
- `m_Text`, `m_FontAsset`, `m_FontSize`, `m_Color`
- `m_Alignment` — `TopLeft`, `TopCenter`, ..., `BottomRight` (9 options)
- `m_Kerning`, `m_LineSpacing`

**UIProgressBarComponent** — Non-interactive fill bar.
- `m_Value`, `m_MinValue`, `m_MaxValue`
- `m_FillMethod` — `Horizontal` or `Vertical`
- `m_BackgroundColor`, `m_FillColor`

### Interactive Widgets

All interactive widgets have an `m_Interactable` flag. Set to `false` to disable input.

**UIButtonComponent** — Clickable button with state-based coloring.
- `m_NormalColor`, `m_HoveredColor`, `m_PressedColor`, `m_DisabledColor`
- `m_State` — Runtime read-only: `Normal`, `Hovered`, `Pressed`, `Disabled`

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
- `m_ScrollDirection` — `Vertical`, `Horizontal`, `Both`
- `m_ScrollSpeed`
- `m_ShowHorizontalScrollbar`, `m_ShowVerticalScrollbar`
- `m_ScrollbarColor`, `m_ScrollbarTrackColor`

## Management screens

Add **UI Data** to a rect in the inspector. Use the same component for a text or progress
binding, a scrolling list or table, a chart, or a tooltip. The widget and the scene own
presentation. The game owns the values and the style asset.

### Bind a value

Publish a named [module view](native-game-module.md#commands-and-state-views) such as
`Traffic` with a `u64 Route` key and `i32 Waiting` counts. A native producer fills one span per
column with `scene.GetGameState().Views.BeginPublish("Traffic", count)`. Finish the writer
before reading. A text or progress widget reads the first row of the first column.
Scalar columns may be `i32`, `u32`, `i64`, `u64` or `f32`. Missing or unsupported values
clear text or set progress to zero. Leave both source and property empty for styling alone.

For a C# source use a public instance auto-property on the widget's own script. The UI
reads its backing field without invoking a getter, command or setter. Supported property
types are the scalar types above and `string`. Computed and static properties are ignored.
Publish computed values to an auto-property in the script update. A nonempty native
source wins over the property. These examples configure an authored text widget.

```csharp
public class Counter : OloEngine.Entity
{
    public int Count { get; private set; } = 42;

    public void OnCreate()
    {
        var data = GetComponent<OloEngine.UIDataComponent>();
        data.Source = "";
        data.Property = nameof(Count);
        data.FormatKey = "traffic.count";
    }
}
```

```lua
local data = entity:GetComponent("UIDataComponent")
data.source = "Traffic"
data.columns = "Waiting"
data.formatKey = "traffic.count"
-- To read the same entity's C# auto-property instead
data.source = ""
data.property = "Count"
```

Place `traffic.count: "Waiting {value}"` under `strings` in
`Assets/localization/en.ololocale`. A format key uses the active string table and
`TextFormatter`. Without a key, text uses the raw value. A publication, locale generation
or binding change invalidates cached output. Each script instance caches its current
backing field. The UI compares numbers and UTF-16 content before formatting a changed value.
A stopped or reloaded script has no retained pointer. Each scene owns its own row slots,
selection and chart data. Play, restore and teardown discard that transient state.

### Recycle rows and draw history

Add a **UI Scroll View** and name a unique `u64` key column. Duplicate or missing keys
produce an empty body. Supply one column for a list or two to 32 comma-separated names
without spaces for a table. The fixed header uses the column names. Click it to sort
ascending, then descending. Ties use ascending key order. Non-finite values sort last
by key in either direction. Column `-1` restores publication
order. Row height is in canvas units. Wheel movement updates the window, and a click
selects a key even across subsequent reordering. No script or entity is created per row.
A row format can use both `{value}` and `{key}`. Cells and tooltips fit one line with
three dots when needed.

```csharp
var table = GetComponent<UIDataComponent>();
table.Source = "Traffic";
table.Columns = "Route,Waiting";
table.KeyColumn = "Route";
table.RowHeight = 26;
table.SortColumn = 1;
table.Descending = true;
table.Tooltip = "@transit.route";
table.Theme = 192947;
table.Style = "Route";
```

```lua
local tableData = entity:GetComponent("UIDataComponent")
tableData.source, tableData.columns = "Traffic", "Route,Waiting"
tableData.keyColumn, tableData.sortColumn = "Route", 1
tableData.descending, tableData.rowHeight = true, 26
tableData.theme, tableData.style = 192947, "Route"
tableData.tooltip = "Route {key}"
```

On a separate rect without a scroll view, set `Source = "History"`, `Columns = "Flow"`
and `ChartType = 1` in C# or `data.source, data.columns, data.chartType = "History", "Flow", 2`
in Lua. Mode 1 draws lines in publication order. Mode 2 draws bars from zero.
Non-finite samples leave gaps. An empty view draws no history.

### Theme and tooltip

Set `Theme` to the registry handle of a `.olotheme` file and `Style` to a named entry.
A game can share one theme across its screens. For example, edit
[Transit.olotheme](../../OloEditor/UIDataProject/Assets/Transit.olotheme) and reimport it.
The next frame reads the new style for every reference. Unreferenced widgets keep their
authored appearance. Panels use `Background`, text uses `Foreground` and `FontSize`,
charts use `Accent`, and buttons, progress bars and scroll views combine these colours.
Optional `Font` and `Icon` handles select a font and an image texture. Use normalized
RGBA values. Keep a text label with icons. The default atlas has limited glyph coverage.
Include the theme and its referenced fonts and textures in the cook. Rebuild the pack
after editing. The player also needs the loose project localization directory.

Hover or focus a widget to show its tooltip. A leading `@` looks up a string-table
key. Otherwise the tooltip is a literal format pattern. For rows, `{key}` follows the
hovered record or the focused selection. Leaving the widget clears hover. Menu Cancel
dismisses the tip. It stays inside the display viewport.

### Reproduce the fixture

Configure the cached preset with `-DOLO_GAME_PROJECT=UIDataProject`. Build Release
`OloRuntime` and `OloEditor` one at a time through the [build lock](../../.claude/skills/run-oloengine/build-lock.ps1).
From `OloEditor/` open `UIDataProject/UIData.oloproj` and press Play, or run
`../bin/Release/OloEditor/OloEditor.exe --build-game=C:/temp/Transit --project UIDataProject/UIData.oloproj --scene Scenes/Management.olo`
with a fresh output directory. Copy the contents of
[Package](../../OloEditor/UIDataProject/Package/README.txt) beside `UIData.exe` and
follow the offline checks there. The fixture publishes 200 rows once a second.
Each of the three panels has a clock, sortable table, list and two charts.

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
