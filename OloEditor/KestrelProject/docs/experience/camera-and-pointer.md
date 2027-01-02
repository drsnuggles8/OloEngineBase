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

## Following somebody

Status: implemented (#2370); not yet judged by the owner.

A click on a guest, somebody at work, a coach or a chair opens a small card at the lower edge: who it is, what they are doing, and the button **Follow**. **C** does the same for whoever is chosen, or else under the pointer. The camera then goes along.

| The player | What happens |
| --- | --- |
| Clicks the button again, or presses C | The view changes between from behind, a little above them, and through their eyes. |
| Holds the right button and moves, or turns the wheel | Looks around them; comes nearer or goes further away. |
| Moves the camera in any other way (keys, middle button), presses Esc or closes the card | It ends. The camera draws back to where the player's own can be, with them still in the picture, and is the player's again. A pointer resting at the screen's edge does not end it. |
| Clicks somebody else | The camera goes over to them. |

- **Where they go, it goes:** in the queue, on the lift, down the run. On a tow it stands beside the rope. At a hut it waits outside, behind where they went in, until they come out, also if it looked through their eyes. When they leave the map, or what it follows is taken away, it ends by itself.
- **Calm.** At the pace of life they keep their place in the picture; their turns, the chair's swing and their steps do not move the camera. At the clock's faster speeds the camera draws back and keeps its direction, and from about 45 metres a second of the player's own time the view through their eyes becomes the one from behind until it is slower again.
- **A station, a tower or a house under the pointer** is what a click means from more than 60 metres, whoever stands before it. With the Guests overlay on, a click on a queue opens its lift. With a building tool in hand C does nothing.
- **Somebody at work** is followed as long as they are there. Following a patroller ends when that one goes home or the day's crew does, not when others come or go.
- **Never in anything:** ground, trees, houses, lift towers, coaches and other people.
- It never starts or goes anywhere by itself. With the interface hidden (F10) it goes on, and C still changes the view.
- There is no groomer to follow: none is drawn yet.

How it works: the view is drawn through the scene's presentation override (`FollowCamera.h`, `FollowRig.h`), and the game's own camera stays where it was until the end. Steps, saves and the state digest are therefore the same with and without it. The drawn weather and the streaming still go by the game's own camera.

The camera only shows the mountain. It never changes what happens on it (principle 5 of the [constitution](../CONSTITUTION.md)).
