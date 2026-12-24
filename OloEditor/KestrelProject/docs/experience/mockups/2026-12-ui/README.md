# KESTREL UI visual directions (December 2026)

The second round, three designs with their own shapes for the owner to choose from, is in [2026-12-ui-shapes](../2026-12-ui-shapes/README.md).

Status: **Owner decision recorded (2026-12-17, [#2071](https://github.com/drsnuggles8/OloEngineBase/issues/2071), part of `#1865`)** — implement **all three** directions as swappable in-game themes, with **Direction 3: Glacier Instrument** as the default. The central token set lives in `KestrelTheme` / `KestrelThemePresets` / `KestrelStyle`, persisted as the player's settings (`UserSettings` `Interface.Theme`; `config/kestrel-preferences.yaml` until #1759) and swapped live via the top-bar `Theme` popover (`ThemePanel`) or Settings > Interface. See also [UX.md](../../UX.md) and [kestrel-game-ui.md](../../../../../../docs/guides/kestrel-game-ui.md).

Every mockup renders the same three screens at **1920×1080** over the same neutral snowy 1950s Alpine valley backdrop, using the CP1 playtest data and the `#2068` layout:

1. **Top HUD bar & speed controls**: `Sun 1 Jan 1950 08:33`, `Snowfall -9 °C, tomorrow 57 % wet, -13 to -2 °C`, `Funds 5,696`, `Guests 0`, `Rating unavailable`, written clock status `Speed 1`, and buttons `‖ 1 2 3 4 5 Advance`.
2. **Build panel & separate Overlays group (`#2068`)**: `Build` holds Lifts (`Rope tow` selected, `T-bar` unaffordable with reason), Pistes (`Draw a piste`), and Buildings (`Ticket office`, `Hut`, `Parking`, `Restaurant`); `Slope`, `Runs`, `Depth`, and `Quality` sit in a separate `Overlays` rail underneath.
3. **Selected lift panel (`#2068`)**: `Lift #1 — Valley lift` (`Rope tow, built 1950`) with RCT-style Red **Closed**, Yellow **Test** (active), and Green **Open** (disabled with reason) buttons, 64 % test progress bar (`18 sim s left`), route state line (`Return piste: closed`) with inline `Open return piste` action, operational telemetry, operators & wages with resort limit controls, and a separated destructive `Demolish` button.

All three keep the center of the viewport clear ("Quiet edges", [U-04](../../UX.md#u-04)) and pair every status colour with a distinct shape, icon, and label ([U-21](../../UX.md#u-21)). Each HTML file is self-contained with inline CSS, inline SVG, and system fonts only (no network requests).

---

## Side-by-side comparison

| Dimension | Direction 1: Alpine Enamel | Direction 2: Timber & Brass | Direction 3: Glacier Instrument |
|---|---|---|---|
| **Files** | [HTML](direction-1-alpine-enamel.html) · [PNG](direction-1-alpine-enamel.png) | [HTML](direction-2-timber-and-brass.html) · [PNG](direction-2-timber-and-brass.png) | [HTML](direction-3-glacier-instrument.html) · [PNG](direction-3-glacier-instrument.png) |
| **Polarity & material** | Light warm porcelain enamel (`#F6F4EE`) with dark-steel hairlines | Dark smoked larch/walnut timber (`#241D18`) with brushed-brass inlay (`#C8A15A`) | Cool frosted slate-glass (`rgba(15, 24, 34, 0.84)`) with frost specular rim |
| **1950s Alpine reference** | Swiss & Austrian cableway station plaques, DIN 1451 signage, ski passes | Grand-chalet lift-house control desk, backlit indicator lamps, brass gauges | Alpine meteorological & engineering instruments, anodized steel cabinets |
| **Typography** | `Bahnschrift` (DIN-derived) + `Segoe UI` | `Georgia` serif titles + `Segoe UI` tabular UI | `Segoe UI Variable` UI + `Cascadia Mono` telemetry |
| **Corner geometry** | Crisp micro-bevel (`4px` / `3px` / `2px`) | Handcrafted chamfered plaques (`8px` / `5px` / `4px`) | Sleek precision cards & pills (`10px` / `6px` / `999px`) |
| **Strengths** | Razor-sharp daytime legibility; fresh, distinctive light-mode look that never feels like generic dark-grey strategy UI | Strongest 1950s romantic Alpine character ([U-01](../../art-direction.md#u-01)); warm contrast over cold snow; tactile RCT lamp switches | Lowest visual weight over snow; smoothest evolution from current `KestrelStyle`; cleanest fit for multi-era theme progression ([U-13](../../art-direction.md#u-13)) |
| **Trade-offs** | Bright surfaces can blend slightly near sunlit snow unless dark top rules and drop shadows stay crisp | Heavier heritage framing takes slightly more visual presence at the edges; needs care in later modern eras | Cooler, more utilitarian feel; less immediately "1950s chalet" on first glance than Timber & Brass |

---

## Direction 1: Alpine Enamel

![Direction 1: Alpine Enamel at 1920x1080](direction-1-alpine-enamel.png)

Source: [direction-1-alpine-enamel.html](direction-1-alpine-enamel.html)

- **Typeface**
  - Display & labels: `Bahnschrift` (fallback: `"DIN Alternate", "Arial Narrow", "Segoe UI", sans-serif`); uppercase tracked micro-labels (`0.08em–0.10em`). Engine mapping: geometric/DIN-style sans or bundled `Roboto` condensed/medium.
  - Body & secondary hints: `Segoe UI` (fallback: `"Helvetica Neue", Arial, sans-serif`); `tabular-nums` everywhere.
  - Numeric readouts: `Bahnschrift` bold tabular (`Consolas` fallback).
- **Palette (hex)**
  - Surfaces: panel `#F6F4EE` at 94 % (`rgba(246, 244, 238, 0.94)`), card `#F6F4EE`, recessed `#ECE9E0`, hover `#E3DFD3`, disabled `#E8E5DC`.
  - Borders: standard `#C5C0B4`, subtle `#DBD7CB`, strong accent rule `#18222D`.
  - Ink: primary `#18222D`, muted `#52606E`, disabled `#8B939B`, inverse `#F8F7F3`.
  - Brand accent: Alpine cobalt `#1D4E89` (hover `#163E6E`, soft fill `#E4EDF7`).
  - Semantic states: Closed `#B92B27` (soft `#FAE9E8`, border `#D99B99`), Test `#E09B1B` / `#B8750A` (soft `#FDF3DF`, border `#D6A548`), Open `#1F7A4D` (soft `#E6F4EC`, border `#97CBB0`).
- **Spacing scale**
  - Base unit `4px`: outer viewport margin `14px` top / `16px` sides, rail-to-panel gap `12px`, Tools-to-Overlays gap `16px`, panel header `12px 14px`, body padding `12px 14px`, section gap `12px`, row gap `5–6px`.
- **Corner radius**
  - Panel `4px`, buttons & cards `3px`, badges & micro-pills `2px`, RCT state lamps `50%`.
- **Icon style**
  - Geometric Swiss transit pictograms, `2px` uniform stroke, square/crisp joins, solid high-contrast silhouettes inside `24px` circular status lamps (square stop, target/ring test, triangle play).
- **Button states**
  - *Normal*: `#F6F4EE` fill, `1px solid #C5C0B4`, subtle `1px` inset bottom bevel.
  - *Hover*: `#E3DFD3` fill, `#52606E` border.
  - *Active / Selected*: `#1D4E89` cobalt fill with `#F8F7F3` ink (tabs/speed underlined; build rows use `#E4EDF7` tint + `4px` left cobalt bar + `SELECTED` badge; active RCT button uses double-bordered amber tint + underlined label).
  - *Disabled*: `#E8E5DC` fill, `1px dashed #C5C0B4`, `#8B939B` ink, plus explicit inline reason line.
  - *Destructive (`Demolish`)*: `#F6F4EE` surface, `#D99B99` border, `#B92B27` ink; hover fills solid `#B92B27` with white text.

---

## Direction 2: Timber & Brass

![Direction 2: Timber & Brass at 1920x1080](direction-2-timber-and-brass.png)

Source: [direction-2-timber-and-brass.html](direction-2-timber-and-brass.html)

- **Typeface**
  - Display & headings: `Georgia` (fallback: `"Palatino Linotype", "Book Antiqua", serif`) for panel titles, lift/tool names, and calendar date. Engine mapping: a classic transitional serif paired with bundled `Open Sans`.
  - Body & numeric readouts: `Segoe UI` (fallback: `"Trebuchet MS", Arial, sans-serif`) with `tabular-nums`, keeping warm open numerals without technical slashed zeros.
- **Palette (hex)**
  - Surfaces: panel gradient `#2A221C` → `#1C1612` at 94 %, solid `#241D18`, raised control `#2F2620`, hover `#3B3028`, recessed inset `#1A1411`, disabled `#221C18`.
  - Borders & inlay: brushed brass `#C8A15A`, highlight `#E2BE78`, standard frame `rgba(200, 161, 90, 0.34)`, subtle divider `rgba(200, 161, 90, 0.18)`.
  - Ink: parchment primary `#F4ECE0`, birch muted `#B8A994`, disabled `#8B7D6C`, dark-on-brass `#1D1611`.
  - Semantic states: Closed `#C94132` (soft `rgba(201, 65, 50, 0.16)`, border `rgba(219, 98, 84, 0.50)`), Test `#DFA02C` (soft `rgba(223, 160, 44, 0.16)`, border `rgba(223, 160, 44, 0.58)`), Open `#3E9660` (soft `rgba(62, 150, 96, 0.16)`, border `rgba(94, 179, 127, 0.45)`).
- **Spacing scale**
  - Base unit `4px`: outer viewport margin `14px` top / `16px` sides, rail-to-panel gap `12px`, Tools-to-Overlays gap `16px`, panel header `13px 15px`, body padding `13px 15px`, section gap `12px`, row gap `6px`.
- **Corner radius**
  - Panel `8px` (with `1px` inset brass hairline), buttons & cards `5px`, badges & tabs `4px`, progress bar & backlit lamps `99px` / `50%`.
- **Icon style**
  - Warm brass engraved line-art (`1.6–1.8px` stroke, round caps & joins). RCT state switches use radial backlit glass lenses with brass bezels and crisp internal glyphs (stop square, test ring, open triangle).
- **Button states**
  - *Normal*: raised timber bevel (`#3A2F27` → `#27201B`), `1px` brass-dim border, subtle warm top specular highlight.
  - *Hover*: lighter timber (`#473A30` → `#312822`), solid `#C8A15A` brass border.
  - *Active / Selected*: brushed brass fill (`#D5AE64` → `#AC833C`) with `#1D1611` dark ink for primary toggles, or brass-tinted timber with `3px` left `#E2BE78` bar for list rows; active RCT switch glows with lit amber lens and underlined label.
  - *Disabled*: recessed `#1A1411` fill, `1px dashed rgba(184, 169, 148, 0.22)`, `#8B7D6C` ink, unlit darkened lens, explicit reason line.
  - *Destructive (`Demolish`)*: `rgba(201, 65, 50, 0.14)` fill, `#DB6254` border, `#F8A196` text; hover fills `#C94132` with white text.

---

## Direction 3: Glacier Instrument

![Direction 3: Glacier Instrument at 1920x1080](direction-3-glacier-instrument.png)

Source: [direction-3-glacier-instrument.html](direction-3-glacier-instrument.html)

- **Typeface**
  - UI labels & prose: `Segoe UI Variable` / `Segoe UI` (fallback: `"Helvetica Neue", Arial, sans-serif`). Engine mapping: bundled `Open Sans` or `Roboto`.
  - Telemetry & numeric readouts: `Cascadia Mono` (fallback: `"Consolas", "SFMono-Regular", monospace`) for clock time, funds, counts, prices, durations, and dimensions.
- **Palette (hex)**
  - Surfaces: frosted slate-glass `rgba(15, 24, 34, 0.84)` (solid fallback `#0F1822` / `#15212E`), cards `rgba(28, 43, 59, 0.78)` (`#1C2B3B`), hover `rgba(41, 61, 82, 0.88)` (`#293D52`), inset track `rgba(10, 17, 25, 0.70)` (`#0A1119`), disabled `rgba(16, 25, 35, 0.55)`.
  - Borders: standard `rgba(186, 214, 240, 0.17)`, top specular rim `rgba(220, 238, 255, 0.24)`, subtle divider `rgba(186, 214, 240, 0.10)`.
  - Ink: snow-white `#F0F5FA`, glacier muted `#96AABF`, disabled `#74899E`, dark-on-cyan `#0D1620`.
  - Brand accent: Okabe-Ito ice cyan `#56B4E9` (bright `#80CBF4`, soft `rgba(86, 180, 233, 0.16)`, border `rgba(86, 180, 233, 0.52)`).
  - Semantic states: Closed `#E05252` (soft `rgba(224, 82, 82, 0.15)`), Test `#E6A82E` (soft `rgba(230, 168, 46, 0.15)`), Open `#38B27A` (soft `rgba(56, 178, 122, 0.15)`).
- **Spacing scale**
  - Base unit `4px`: outer viewport margin `14px` top / `16px` sides, rail-to-panel gap `12px`, Tools-to-Overlays gap `16px`, panel header `13px 15px`, body padding `13px 15px`, section gap `12px`, row gap `6px`.
- **Corner radius**
  - Panel `10px`, cards & buttons `6px`, segmented tab buttons `4px`, speed track / action buttons / status pills `999px`.
- **Icon style**
  - Precision monoline telemetry icons (`1.75px` stroke, round caps) with segmented instrument progress bars and top-bar colour-coded RCT switch modules (`3px` top indicator stripe + circular icon badge).
- **Button states**
  - *Normal*: translucent slate card (`#1C2B3B` at 78 %), `1px` cool frost border.
  - *Hover*: elevated slate (`#293D52` at 88 %), brighter frost border.
  - *Active / Selected*: ice-cyan tint (`rgba(86, 180, 233, 0.16)`), `1px` cyan border, `3px` left or `2px` bottom cyan indicator bar, `#80CBF4` text; primary CTA pills use solid `#56B4E9` with `#0D1620` ink.
  - *Disabled*: dimmed slate (`rgba(16, 25, 35, 0.55)`), `1px dashed rgba(150, 170, 191, 0.22)`, `#74899E` ink, muted indicator bar, explicit inline reason.
  - *Destructive (`Demolish`)*: pill with `rgba(224, 82, 82, 0.15)` fill, `rgba(224, 82, 82, 0.48)` border, `#F89B9B` ink; hover fills `#E05252` with white text.

---

## In-game captures

`KestrelUiThemeVisualEvidence` renders `KestrelStart.olo` at 1920×1080 in four stages per theme: the mockup view (Build menu on Lifts and a lift in its test run), Research with the Slope legend, the Theme popover and the Advance dialog. [`ingame/`](ingame/) holds the mockup view per direction (`direction-*.png`) and the other stages as one contact sheet per direction (`direction-*-panels.png`); those sheets were taken while the HUD still had its interim pause menu, which #1759 replaced with the app shell's pause menu.

`KestrelMenuVisualEvidence` (#1759) captures the front end the same way, offscreen at 1920×1080 in each theme: the main menu (keyboard focus on its first button), Settings on each tab, Credits and Load over `KestrelShell.olo`, and the pause menu and Settings from it over a paused `KestrelStart.olo`. It draws the shell's own screens and applies no setting: the Display tab shows a fixed list of video modes, not the machine's monitors. Run `Kestrel-Tests --gtest_filter=KestrelMenuVisualEvidence.*` with `OLO_KESTREL_MENU_VISUAL=gl` or `vulkan`; the PNGs go to `OloEditor/assets/tests/visual/KestrelMenu_*`.

## Mapping to one central theme (`KestrelTheme` / `KestrelStyle` / `#1929`)

All three directions are implemented as presets (`KestrelThemePresets.GlacierInstrument`, `KestrelThemePresets.AlpineEnamel`, `KestrelThemePresets.TimberAndBrass`) over one central `KestrelTheme` token class read live by `KestrelStyle` (ready to feed `#1929`'s theme asset). **Glacier Instrument** is the default; players switch between all three at runtime via the top-bar `Theme` control with no restart, and the choice persists in the player's settings (`UserSettings` `Interface.Theme`, separate from save games; #1759 moved it there from `config/kestrel-preferences.yaml`, and the front-end menus use the same themes).

- **Color tokens**: `Surface`, `SurfaceRaised`, `SurfaceInset`, `Hover`, `Pressed`, `ActiveFill`, `ActiveBorder`, `DisabledFill`, `Border`, `BorderSubtle`, `BorderStrong`, `Text`, `TextMuted`, `TextDisabled`, `TextInverse`, `ActiveText`, `TextOnState`, `Accent`, `AccentHover`, `AccentSoft`, `StateClosed`, `StateTest`, `StateOpen`, and `StateNeutral` (each with solid, soft tint, border, and foreground text variants). In-game `GlacierInstrument` and `TimberAndBrass` presets raise secondary ink over the static HTML mockups (`TextMuted` `#C6D8EA` / `#DFD3C1`, `TextDisabled` `#A6BCD2` / `#B8A994`, `StateNeutralText` `#D4E2F0` / `#E8DCCB`) so every active and secondary text token meets WCAG 2.1 `≥ 4.5:1` on composited panels over bright snow (pinned in `ThemeChecks`).
- **Typography tokens**: `DisplayFont`, `BodyFont`, `NumericFont`, `HeadingSize`, `BodySize`, `MicroLabelSize`, `MicroLabelTracking`. Fonts live under `OloEditor/assets/fonts/` (`OpenSans` and `Roboto`, Apache 2.0; `Caladea`, SIL Open Font License 1.1, `OloEditor/assets/fonts/caladea/OFL.txt`):
  - **Glacier Instrument (default)**: `OpenSans-SemiBold.ttf` (display), `OpenSans-Regular.ttf` (body), `Roboto-Medium.ttf` (numeric).
  - **Alpine Enamel**: `Roboto-Bold.ttf` (display), `Roboto-Regular.ttf` (body), `Roboto-Medium.ttf` (numeric).
  - **Timber & Brass**: `Caladea-Bold.ttf` (classic transitional serif display, SIL OFL 1.1), `OpenSans-Regular.ttf` (body), `OpenSans-SemiBold.ttf` (numeric).
- **Metrics tokens**: `PanelRadius`, `ControlRadius`, `PillRadius`, `BorderWidth`, `PanelPadding`, `SectionGap`, `RowGap`, `EdgeMargin`.
- **Shapes in game (`KestrelChrome`, on the engine's styled UI primitives, `#2078`)**: lengths and type sizes are these mockups' pixels at 1920×1080, converted at 1280/1920 canvas units per pixel. Floating panels are rounded (`PanelRadius`), bordered (`Border`), vertical-gradient cards with a drop shadow; inner cards, tab strips, rows and the Closed/Test/Open tiles use `ControlRadius`; badges, the speed track and the `SELECTED` mark are pills; the rails, build rows, close buttons and state lamps use vector icons from the engine's instrument atlas (`lift`, `piste`, `building`, `slope`, `runs`, `depth`, `quality`, `stop`, `test`, `open`, `clock`, `snow`, `close`); the test run is an 18-segment bar.
- **Iconography & states**: shared glyph set plus active-marker prefix (`> `) and shape+text status cues so accessibility ([U-21](../../UX.md#u-21)) holds identically across light and dark themes and across historical era themes ([U-13](../../art-direction.md#u-13)).
