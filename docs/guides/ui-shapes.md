# Styled UI widgets

Use a panel or button for a rounded surface and a child text entity for its label. Set
`Pill` on a short panel to make a badge. Set `IconName` on a square image for a tinted
vector glyph. Position and size it with its rect transform.

## C# and Lua

```csharp
var card = GetComponent<UIPanelComponent>();
card.CornerRadii = new Vector4(10, 10, 6, 6);
card.BorderWidth = 1;
card.BorderColor = new Vector4(0.66f, 0.81f, 0.94f, 0.24f);
card.Gradient = true;
card.GradientEnd = new Vector4(0.06f, 0.09f, 0.13f, 0.94f);
card.ShadowOffset = new Vector2(0, 9);
card.ShadowBlur = 28;
card.ShadowColor = new Vector4(0, 0, 0, 0.45f);
```

```lua
local script = {}

function script.OnCreate(entityID)
    local bar = entity_utils.get_component(entityID, "UIProgressBarComponent")
    if not bar then
        return
    end
    bar.segments = 18
    bar.segmentGap = 1
    bar.cornerRadius = 2
    bar.value = 0.64
end

return script
```

Corner radii run clockwise from the top left. All lengths are in canvas units.
The shader clamps each radius to half the short edge. A pill always uses that limit.
Panels with a background texture retain textured drawing unless `TextureTile` is set
([below](#outlines)). Negative scale mirrors
corner radii, vertical gradients, shadow offsets and icons while keeping borders
and quads visible. A mirrored progress bar keeps its segment gaps and fills and
lays its segments out from the other end. The gradient runs from
the background or current button fill at the top to the specified colour at the bottom.
Give a dashed border a positive width. Disabled buttons use dashes by default.
Disabled takes precedence over pressed, hover and selected. Selection persists
when the pointer leaves.

A single segment gives a continuous bar. Up to 256 segments share the available
length after gaps. The last active segment fills proportionally. Both horizontal
and vertical bars start at the top left.

## Outlines

`Outline` cuts a panel or button to another shape. Its border, painted line, light, thickness and
shadow all follow that outline, on OpenGL and Vulkan alike. `OutlineSize` and `CornerRadii` mean, per
outline:

| Outline | `OutlineSize` | `CornerRadii` |
| --- | --- | --- |
| `Rounded` | - | each corner's radius |
| `Notched`, `Cut` | - | how far each corner is bitten out round or cut off straight |
| `Tag` | width of the hole for a string, near the left end | how far each corner is cut off straight |
| `ArrowRight`, `ArrowLeft`, `Pennant` | depth of the point | the first rounds every corner |
| `Triangle`, `Diamond` | - | the first rounds every corner |
| `Ellipse` | - | - |
| `Arc` | thickness of the ring | - (`OutlineAngles`: start and sweep) |
| `Needle` | thickness at the root | - (`OutlineAngles`: direction, and the tail as a share of the length) |
| `Line` | thickness | - (from the top left to the bottom right; a negative width or height turns it) |
| `Arched`, `Gabled` | height of the arch or ridge | the plate's corners (`Arched`) |
| `Scalloped`, `Perforated`, `Torn` | length of one scallop, hole spacing or wave | depth on the top, right, bottom and left edge |

Angles are degrees clockwise from twelve o'clock. A needle turns round the middle of its rect.

| Property | What it draws |
| --- | --- |
| `LineColor`, `LineWidth`, `LineInset` | a painted line that follows the outline inside it (not on a scalloped edge) |
| `Sheen` | 0 to 1: light on the upper part, shade on the lower, a glint on edges facing up |
| `Depth` | the plate's thickness under its lower edge; a pressed button sinks by it |
| `Hatch` | diagonal strokes in `LineColor`, this far apart; negative slants the other way |
| `Radial` | the gradient runs from the middle to the edge |
| `TextureTile` (panels) | the background texture repeats every so many units inside the outline, right and down from the middle, times the background colour |

```csharp
panel.Outline = (int)UIOutline.Notched;
panel.CornerRadii = new Vector4(13, 13, 13, 13);
panel.LineColor = new Vector4(1, 1, 1, 1);
panel.LineWidth = 2;
panel.LineInset = 7;
panel.Sheen = 1;
```

Hit testing stays the rect. Shapes with different textures cannot share a draw call, so a screen that
alternates between materials draws one batch per change.

## Text that wraps and measures

`UITextComponent.WordWrap` breaks lines at the rect's width. `Measure(maxWidth)` returns the canvas
units a label takes at the size it is drawn, after the player's UI text scale; with a width it
answers for the wrapped text. A script that sizes its panels from `Measure` fits every text scale:
`UILayoutSystem` itself never looks at font sizes.

## Theme tokens

Set the widget's `UIDataComponent` theme handle and style name to use an
`.olotheme` entry. The scene applies theme colours and then shape tokens to a
temporary copy of the panel, button or progress bar. Missing shape tokens keep
the widget's current values. Button state determines the border at draw time.
For a custom draw, load the asset through `AssetManager::GetAsset<UITheme>(handle)`
and call `theme->Styles().at("Switch").Shape.Apply(button)` on a copy.

```yaml
Styles:
  Switch:
    Background: [0.12, 0.18, 0.24, 1]
    CornerRadii: [6, 6, 6, 6]
    BorderWidth: 1
    Border: [0.66, 0.81, 0.94, 0.24]
    Hover: { Background: [0.16, 0.24, 0.32, 1] }
    Pressed: { Background: [0.06, 0.09, 0.14, 1] }
    Selected: { Background: [0.30, 0.27, 0.20, 1], Border: [0.95, 0.68, 0.16, 1] }
    Disabled: { Background: [0.10, 0.15, 0.19, 1], DashedBorder: true }
  Card:
    CornerRadii: [10, 10, 10, 10]
    GradientEnd: [0.06, 0.09, 0.13, 0.94]
    ShadowOffset: [0, 9]
    ShadowBlur: 28
    ShadowColor: [0, 0, 0, 0.45]
  Badge:
    Pill: true
  Sign:
    Outline: ArrowRight
    OutlineSize: 20
    Line: [1, 1, 1, 1]
    LineWidth: 2
    LineInset: 6
    Sheen: 1
    Depth: 2
  Progress:
    Accent: [0.95, 0.68, 0.16, 1]
    Segments: 18
    SegmentGap: 1
    CornerRadius: 2
```

## Instrument icons

[Instrument.svg](../../OloEngine/src/OloEngine/UI/Instrument.svg) is original OloEngine
artwork. The atlas contains `lift`, `piste`, `building`, `slope`, `runs`, `depth`,
`quality`, `stop`, `test`, `open`, `demolish`, `clock`, `snow`, `funds`, `guests`,
`close`, `research`, `theme`, `problems`, `pause`, `no`, `check`, `plus`, `minus`,
`save`, `load`, `left`, `right`, `down`, `star`, `figure`, `coin`, `clear`, `cloudy`,
`rain`, `fog`, `storm`, `chair`, `tbar`, `rope`, `undo`, `redo`, `resort`, and the patterns of a
[terrain data overlay](terrain-data-overlay.md) for its legend: `diagonal`, `antidiagonal`,
`crosshatch`, `dots`, `horizontal` and `vertical`; then `bell`, `cross`, `flag`, `money`, `groom`, `pencil`, `eye`,
`advance` and `wind`. An unknown name falls back to the image's ordinary texture or colour.
The build embeds the sheet's absolute M and L paths. Renderer startup creates a
signed distance atlas from the round strokes. Cooked games need no loose SVG.

## Selected lift example

A progress bar with a `SegmentIcon` draws one icon per segment instead of a block: 28 `figure`s with
19 filled say "19 of 28", and a rating of 3.9 fills nine tenths of the fourth `star`, from the left in a
horizontal bar and from the top in a vertical one.

`AllPaths/UIShapesEvidenceTest.OutlinesCutThePlatesTheyName` draws every outline and reads it back.
Run `AllPaths/UIShapesEvidenceTest.SelectedLiftCard/Forward` from `OloEditor`.
Set `OLO_UI_EXPORT_SCENE` to a new local `.olo` path to save the example for the
editor. The fixture writes editor and runtime captures under `assets/tests/visual`.
Use `OLO_UI_4K=1` for the same card at twice the reference scale.
