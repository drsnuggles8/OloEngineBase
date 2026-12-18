# Management screens

Add **UI Data** to a rect in the inspector. Use the same component for a text or progress
binding, a scrolling list or table, a chart, or a tooltip. The widget and the scene own
presentation. The game owns the values and the style asset.

## Bind a value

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

Attach this Lua script to the text widget. `OnCreate` receives the widget's entity ID.

```lua
local script = {}

function script.OnCreate(id)
    local data = entity_utils.get_component(id, "UIDataComponent")
    data.source = "Traffic"
    data.columns = "Waiting"
    data.formatKey = "traffic.count"
end

return script
```

To read the same entity's C# auto-property instead, replace the `source` and `columns`
assignments with `data.source, data.property = "", "Count"`.

Place `traffic.count: "Waiting {value}"` under `strings` in
`Assets/localization/en.ololocale`. A format key uses the active string table and
`TextFormatter`. Without a key, text uses the raw value. A publication, locale generation
or binding change invalidates cached output. Each script instance caches its current
backing field. The UI compares numbers and UTF-16 content before formatting a changed value.
A stopped or reloaded script has no retained pointer. Each scene owns its own row slots,
selection and chart data. Play, restore and teardown discard that transient state.

## Recycle rows and draw history

Add a **UI Scroll View** and name a unique `u64` key column. Duplicate or missing keys
produce an empty body. Supply one column for a list or two to 32 comma-separated names
without spaces for a table. The fixed header uses the column names. Click it to sort
ascending, then descending. Ties use ascending key order. Non-finite values sort last
by key in either direction and leave blank cells even with a format key. Column `-1` restores publication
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
local script = {}

function script.OnCreate(id)
    local tableData = entity_utils.get_component(id, "UIDataComponent")
    tableData.source, tableData.columns = "Traffic", "Route,Waiting"
    tableData.keyColumn, tableData.sortColumn = "Route", 1
    tableData.descending, tableData.rowHeight = true, 26
    tableData.theme, tableData.style = 192947, "Route"
    tableData.tooltip = "Route {key}"
end

return script
```

For a chart, add UI Data to a separate rect without a scroll view. In C# set
`Source = "History"`, `Columns = "Flow"` and `ChartType = 1`. In Lua use the text widget's
`OnCreate` above and replace all three assignments after the lookup with
`data.source, data.columns, data.chartType = "History", "Flow", 2`.
Mode 1 draws lines in publication order. Mode 2 draws bars from zero.
Non-finite samples leave gaps. An empty view draws no history.

## Theme and tooltip

Set `Theme` to the registry handle of a `.olotheme` file and `Style` to a named entry.
A game can share one theme across its screens. For example, edit
[Transit.olotheme](../../OloEditor/UIDataProject/Assets/Transit.olotheme) and reimport it.
The next frame reads the new style for every reference. Unreferenced widgets keep their
authored appearance. Panels use `Background`, text uses `Foreground` and `FontSize`,
charts use `Accent`, and buttons, progress bars and scroll views combine these colours.
The optional `Font` applies to labels, input text and placeholders, dropdown selections
and options. `Icon` selects an image texture. Use normalized
RGBA values. Keep a text label with icons. The default atlas has limited glyph coverage.
Include the theme and its referenced fonts and textures in the cook. Rebuild the pack
after editing. The player also needs the loose project localization directory.

Inside a scroll view, only the visible part of a UI Data widget accepts a press.
Scrolling a control completely out of view clears its focus and cancels a slider drag.

Hover or focus a widget to show its tooltip. A leading `@` looks up a string-table
key. Otherwise the tooltip is a literal format pattern. For rows, `{key}` follows the
hovered record or the focused selection. Leaving the widget clears hover. Menu Cancel
dismisses the tip. It stays inside the display viewport.

## Reproduce the fixture

Configure the cached preset with `-DOLO_GAME_PROJECT=UIDataProject`. Build Release
`OloRuntime` and `OloEditor` one at a time through the [build lock](../../.claude/skills/run-oloengine/build-lock.ps1).
From `OloEditor/` open `UIDataProject/UIData.oloproj` and press Play, or run
`../bin/Release/OloEditor/OloEditor.exe --build-game=C:/temp/Transit --project UIDataProject/UIData.oloproj --scene Scenes/Management.olo`
with a fresh output directory. Copy the contents of
[Package](../../OloEditor/UIDataProject/Package/README.txt) beside `UIData.exe` and
follow the offline checks there. The fixture publishes 200 rows once a second.
Each of the three panels has a clock, sortable table, list and two charts.
