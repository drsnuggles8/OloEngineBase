# KESTREL UI: three designs with their own shapes (December 2026)

Status: **approved by the owner on 2026-12-22** (#2095, comment "They're fine, you can push them into the game"). Enamel signs is the shape of the Alpine Enamel theme, Wood and brass that of Timber and Brass, Map and notebook a theme of its own; Glacier Instrument stays as it is. What the game draws: [kestrel-game-ui.md](../../../../../../docs/guides/kestrel-game-ui.md#style-and-layout). They follow the first round, the [colour themes of 2026-12](../2026-12-ui/README.md), and keep its layout: the HUD at the edges, the mountain free.

| Page | Shapes and material | How numbers are shown |
|---|---|---|
| [1 Enamel signs](enamel-signs.html) | painted steel: arrow signs on a post, notched plates, discs, triangles, punched tickets | counted in small figures and coins |
| [2 Wood and brass](wood-and-brass.html) | notice boards with a roof, cut boards, brass plates, lamps, a lever | dials with a red part, drum counters |
| [3 Map and notebook](map-and-notebook.html) | paper, index tabs, stamps, labels, pencil | curves over time, a height profile |

Open a page in a browser. The bar at the bottom switches the screen, the text size (100 or 200 %) and the window (1920x1080 or 1280x720); everything can be pointed at and pressed.

## Rules all three follow

- **Large text:** a panel first grows, then its content wraps, then its middle scrolls with "More below". Title and buttons stay in view. Tools and panels start under the lowest edge of the top bar, and no panel covers another (#2097).
- **No meaning by colour alone:** every state also has a word, a symbol or another shape.
- **Contrast** is at least 4.5 to 1 against the pixels behind each letter. `node capture.mjs --check` measures it, together with text that is cut off, too small or off the screen, and panels that overlap.
- The texts and prices are the game's. The resort (one Saturday in January 1956) is made up so that all figures agree.

## Files

`node capture.mjs <folder>` writes the pictures (Edge or Chrome, no packages). `python make_textures.py` draws the textures.

- **Textures** are KESTREL's own work, except the contour lines in `img/map.jpg`: produced using Copernicus WorldDEM-30 © DLR e.V. 2010-2014 and © Airbus Defence and Space GmbH 2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved ([NOTICE](../../../../Assets/Terrain/SliceValley/NOTICE.txt)). `img/bg-*.jpg` are captures of the game.
- **Fonts** are under the SIL Open Font License 1.1, unmodified, each with its `OFL.txt`: Barlow Semi Condensed; Vollkorn and Alegreya Sans; Caveat, Patrick Hand and Courier Prime. The game already ships Caladea under this licence from `OloEditor/assets/fonts/`. The allowlist in `Assets/Credits/Credits.yaml` does not name it, so fonts for the build go to the same engine folder.
