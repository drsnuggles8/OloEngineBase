# Problems: what does not work, why, and what helps

Status: implemented by #2177. The owner keeps the warning at 14 days of cash and the row from a tenth of a star as they
are, and a piste without snow as a warning (2026-12-25); the other numbers are proposed ([EXP-05](../OPEN_QUESTIONS.md)),
not decided. No human has played it. Code: `Source/Kestrel/Presentation/Problems.h`. Applies [G-07](guests-and-networks.md#g-07),
[AUD-14](../experience/art-direction.md#aud-14) and constitution principles 4 and 7.

The player always learns why something does not work, and what to do. One reading of the game's state feeds the list
of problems, the panel of the thing itself and the text under the pointer.

## One sentence, one place

**The system that decides a state words it.** Every reader takes the sentence from there:

| state | worded by |
|---|---|
| closed, on its test run, closed for now | `Construction::Describe`, `Construction::DescribeClosures` |
| why a lift does not run | `Lifts::Describe` |
| why a queue is long, which lift holds everything up today, and what helps | `GuestFlow::DescribeQueue`, `GuestFlow::DescribeRemedy` |
| why the snow keeps a piste shut, and when it usually opens | `Snow::DescribeCover`, `Snow::DescribeOpening` |
| grooming, snow guns and reservoirs | `Snow::Describe` |
| a piste's opening sweep | `Patrol::Describe` |
| why no guests come to a building | `Guests::Describe` |
| why a ski school does not teach | `SkiSchool::Describe` |
| what guests put up with, and what helps | `Reputation::Describe` |

`Problems` adds what helps, how bad it is and the name. The scripts hold no copy of these words: they ask for them with
`Problems_GetList`, `Problems_GetAbout` and `Problems_GetWords`. Never word a state a second time in C#.

**A new state needs a cause.** Add the value before `Count` in its enum, word it in the `Describe` above and give it a
case in `Problems::Of`. `KestrelProblemStates` walks through every value and fails on one without a sentence, with one
longer than a line of the panel (56 characters), or without a remedy or an outlook.

**Advice the player can follow.** Snow guns, and making snow, are named only once their research is done
(`Snow::HasGunResearch`). Before that nothing the player can do brings snow: the panel and the list then give the outlook
("It usually opens around New Year."), without the word *Helps*. A time of the year and never a number of days: a message keeps its words.

**The same order everywhere.** The panel gives the state, the reason, what comes by itself and what helps. Keys stand in the tooltips of the buttons. A piste's panel words its state in `PisteStatus` (`Waits for snow`), from the same rows. The text under
the pointer starts with the name and the state (`Larch Meadow   Closed for now`), then the reason. An open piste that lacks snow, or that the patrol has not swept yet, is `Closed for now` there, and `Waits for snow` or `Waits for the patrol` in its panel. An open lift that stands still is `Stopped` under the pointer and `Open, but stopped` in its
panel.

## How bad

| level | meaning | shown |
|---|---|---|
| Expected | as the player left it, or as the hour or the season wants it | at the thing only |
| Note | it will not fix itself: built and never opened, tested and never opened, not groomed to the end; the lift that holds everything up today while its queue is short; a road, a piste or another lift that leaves too little room for the queue, so it folds tightly (#2377); or a piste that waits for its sweep while the lifts run | in the list |
| Warning | it costs guests' patience or money now: a long queue, a piste shut for want of snow or without a patrol, a building nobody gets to, a lift the wind stopped | in the list |
| Serious | it does not work at all: a lift that does not run or has no way back, debt; and a hurt skier | in the list |

Red means Serious and nothing else. The number on the problems sign has the colour of the worst row: red, amber for a
warning, plain when there are only notes.

The list has the worst first. Problems with the same cause, sentence and remedy are one row: `Lift #1, Lift #4 and 3
more do not run`. Pistes without snow share a row too, though each has its own depth and date, and so do lifts
the wind stopped: `Lift #1 and Lift #4 stopped: too much wind`. A queue and a hurt skier keep their own row, because their sentences hold their own numbers. **Show**
goes to the first thing of a row.

<a id="the-lift-that-holds-everything-up"></a>
**The lift that holds everything up (#2293)** is the one with the longest average wait today, once that passes 10 minutes
([`Kestrel.GuestOutlook`](economy.md#word-of-mouth)). It has one row, the same as a long queue: `Lift #4: 120 waiting, 14 min`
while people wait too long, and `Lift #4: holds everything up today`, as a note, while they do not. After closing time it is
`Lift #4: held everything up today` until midnight, for planning the next lift. The reason gives the average wait each time. It is read again once an hour, so it does not come and go with the queue; at midnight it ends. A
lift that stands still for another reason than the hour says only that reason.

A warning or something serious that begins is also a [message](../../../../docs/guides/kestrel-game-ui.md#messages),
except what costs today's rating.

## What is checked

- **Lifts**: closed, testing, closed for now, no operator, no line, unknown type, out of hours; in the slice valley also
  no way back down, a closed way back, and a bottom station guests can neither walk to nor reach by other lifts; a queue
  the module has a remedy for. A lift or piste that is part of a longer round needs no way back of its own: guests have
  to get to it and from it to a station they walk to from the coach stop, over any lifts and pistes. No way home, a closed
  one, or a closed way there is said at each of them. A piste is also asked whether that round works now: when it needs a lift
  that stands still, or crosses a piste that waits for its sweep, the piste says so, unless another round serves it.
  In season an open lift from which guests get to no open hut or restaurant, over any lifts and pistes, says so and
  names a built one that stands closed there.
- **Pistes**: closed, closed for now, no lift, a closed way on, waiting for the opening sweep, never checked, a hurt
  skier, too little snow to open ([#2169](snowpack.md)), and what the last night shift left undone. Outside its
  [hours](piste-network.md#opening-hours) a piste says `Opens at 08:30.` or `Closed for today.`, and one behind it that a closed piste
  is on the way; both as the hour wants it. Hours longer than the lifts' or after dark are a note. Before the season thin
  snow is said at the piste only. A piste without snow that nobody can reach says both. A lift whose way down lacks snow says so at the lift; the piste has the row.
- **Buildings**: closed, testing, closed for now; a kitchen or ski school no guest gets to; a restaurant or hut
  that was full when 10 or more guests looked for a seat today ([seats](guests.md#seats)); a school without
  instructors, snow or places; a gun without a piste, water, money or research.
- **The resort**: a day in the season on which 20 people or more thought of coming and nobody did (`NobodyComes` in the scripts): it
  cites the row of the lift closest to serving them, or of its piste, or else says that a day pass is dear or that nothing was
  open while guests set out. It is serious, except when only snow is missing: then it is a warning and stands for the
  snow's own row; cash below zero, an overdue loan, frozen credit; cash that lasts less than 14 days at the average loss
  of the last seven closed days; the three troubles that cost today's rating the most, from 20 guests on, when they cost
  a tenth of a star or more. Guests who go home hungry, and guests who go home cold, have a row each, from 20 of them
  and one in twenty of the day's on. They count from the moment they give up, so some of them are still on the way.

A refused command gives its reason where it was given: in the tool's line, on the notice, in the Built tab and in the
Finance panel. It is not a problem of the resort and is not in the list.

## Reading changes nothing

Every function takes a const scene; nothing here is saved or digested (G-17). `KestrelInvariance` replays every scenario
to its recorded digest with the list read before each step (`*_GuestFlow`). The HUD reads the list about once a second.
