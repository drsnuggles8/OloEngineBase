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
Panels with a background texture retain textured drawing. Negative scale mirrors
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
  Progress:
    Accent: [0.95, 0.68, 0.16, 1]
    Segments: 18
    SegmentGap: 1
    CornerRadius: 2
```

## Instrument icons

[Instrument.svg](../../OloEngine/src/OloEngine/UI/Instrument.svg) is original OloEngine
artwork. The atlas contains `lift`, `piste`, `building`, `slope`, `runs`, `depth`,
`quality`, `stop`, `test`, `open`, `demolish`, `clock`, `snow`, `funds`, `guests`
and `close`. An unknown name falls back to the image's ordinary texture or colour.
The build embeds the sheet's absolute M and L paths. Renderer startup creates a
signed distance atlas from the round strokes. Cooked games need no loose SVG.

## Selected lift example

Run `AllPaths/UIShapesEvidenceTest.SelectedLiftCard/Forward` from `OloEditor`.
Set `OLO_UI_EXPORT_SCENE` to a new local `.olo` path to save the example for the
editor. The fixture writes editor and runtime captures under `assets/tests/visual`.
Use `OLO_UI_4K=1` for the same card at twice the reference scale.
