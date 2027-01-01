# Player stories

Before a playtest build goes to the owner, a session that built none of its features plays these ten stories in the
packaged game. Tests check the parts; the stories check that a player gets from the start to a running resort.

Approved by the owner on 2026-12-25 as part of the playtest checks. The numbers in the stories are first guesses.

## How to play them

1. Play the packaged build, not the editor, with mouse and keyboard only. No console, no test commands, no edited saves.
2. Do not read the code or the pull requests first. Use only what the game shows. If you need more, the story is *unclear*.
3. The stories name a goal, not the clicks. Write down the way you took.
4. Stories 1 to 6 are one game, played in order. The others may start from its save.
5. Take a picture at the end of each story and whenever something looks wrong.

| Result | Meaning | What happens |
|---|---|---|
| **Worked** | Goal reached with what the game shows | Nothing |
| **Unclear** | Goal reached, but by guessing or searching | Goes on the build's page under "not good yet" |
| **Failed** | Goal not reached, or something was plainly broken | Fixed before the build is delivered, unless the owner takes it as it is |
| **Not in this build** | The feature named under *Needs* is missing | Named on the build's page |

A session cannot judge whether the game is fun or looks good. That stays with the owner.

## The stories

| # | Story | It worked when | Look out for | Needs |
|---|---|---|---|---|
| 1 | **A new game.** Start one and find out what to do first. | Within a minute you know the first goal and where to begin. | Long texts, more than one goal at once, words nobody explained. | #2285 |
| 2 | **The first lift.** Build a lift and test it; it opens by itself. | The lift runs, and the game showed at each step what was missing. | A test that waits without saying why, for example in a pause. A preview that does not look like the lift. | |
| 3 | **The first run.** Build a piste down from the lift and open it. | It is open, or the game says what it waits for, for example snow, and roughly until when. | Numbers in the panel you cannot explain. | |
| 4 | **Opening day.** Go to the start of the season and wait for guests. | The date is right, the game stops there, and the first guests come. | Not knowing where Advance will stop. Guests who appear out of nothing. | #2209 for the arrival |
| 5 | **One guest's day.** Follow one guest from arriving to leaving. | The guest rides up, gets off in time, skis down and goes home. | Standing still for more than a minute without a visible reason. Sliding, jumping, going through things. | |
| 6 | **Something goes wrong.** Close the lift while guests are using it, then put it right. | The game says what is wrong and what helps, and the message goes away afterwards. | Guests stuck for good. A message that stays, or that names no way out. | |
| 7 | **Short of money.** Spend nearly everything, try to build more, then undo or remove something. | The game says how much is missing. Money, goals and lists agree after the undo. | Money that disappears without an entry. | |
| 8 | **A pause.** Pause in snowfall, look around for a minute and plan a building. | Clouds, shadows, fog, trees and snowflakes stand still, and the camera moves smoothly. | Anything that moves by itself. A lower frame rate than while running. | #2281 |
| 9 | **Come back tomorrow.** Save, quit to Windows, start again and continue. | Snow, money, date, goals, buildings and guests are as you left them. | Compare two pictures from the same camera, before and after. | |
| 10 | **A bad day.** Watch a day with snow or fog at every speed, near and far, with each overlay once. | You can always see what the resort is doing, and nothing flickers. | Long stops, trees or snow that look broken under an overlay. | #2282 |

## After every playtest

Every point the owner raises gets one more answer besides its fix: **what should have caught this?**

| Answer | What to do |
|---|---|
| A test or an automatic check | Add it in the same pull request as the fix. Show that it fails without the fix. |
| A story | Change a story here, or add one. Keep the list at about ten: drop or merge one that has found nothing for a long time. |
| Only a person | Say so in the pull request. Taste, fun and looks belong here. |

A new written rule is the last choice: rules here are many already, and a check cannot be overlooked.
