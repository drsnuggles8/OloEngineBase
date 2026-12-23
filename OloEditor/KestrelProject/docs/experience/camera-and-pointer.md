# Camera and mouse pointer: how they behave

Status: implemented for the owner's trial (#2205); not yet judged by the owner. Serves [U-03](UX.md#u-03), [U-07](UX.md#u-07) and [U-21](UX.md#u-21).

**One idea: the player takes hold of the ground under the pointer.** Whatever the camera then does, that place stays under the pointer.

| The player | What happens |
| --- | --- |
| Holds the right button and moves | The view turns and tilts around the place under the pointer. The pointer is hidden and held, so the turn never ends at the edge of the screen; afterwards it is back where it was. Sideways looks to the side, down looks down. Half a screen height is a quarter turn at every resolution. |
| Turns the wheel | The camera moves towards or away from the place under the pointer. |
| Holds the middle button and moves | The ground moves with the pointer. Let go while moving and it glides to a stop. |
| Uses W A S D, the arrows or the screen's edge | The camera moves over the mountain, faster the higher it is. It follows the shape of the mountain and not every bump. After a drag the edge does nothing until the pointer has been away from it. |
| Uses Q, E, Page Up or Page Down | Turning and zooming around the middle of the view. |

- **Tilt.** Far away the camera looks down as on a map; close up it looks across the slope. A tilt the player chose is kept: someone who looks straight down does so at every height.
- **Answer.** The camera moves in the same picture as the hand and comes to rest softly within a quarter of a second. It does the same at 30, 60 and 144 pictures a second.
- **Ground and buildings.** The camera never goes into the ground, a building or a lift station. In its way it rises around the place it looks at and comes back down afterwards. Zooming in stops there.
- **Sky under the pointer.** Then the middle of the view is used. Places more than four view distances away are treated as if they were at that distance, so a small movement never throws the camera across the valley.
- **Pointer.** Five shapes in the colours of the chosen theme: select, build, not here, move the ground, turn. Each has its own outline, so they do not depend on colour. Windows draws the pointer, so it never lags behind the hand, and it is drawn for the screen's scaling.
- **Settings > Controls:** turning speed, and one switch each to turn the sideways and the up/down direction round.

The camera only shows the mountain. It never changes what happens on it (principle 5 of the [constitution](../CONSTITUTION.md)).
