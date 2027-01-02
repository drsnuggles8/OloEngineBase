# Ski school: lessons, instructors, prices and skill

Status: technical contract of the native module (#1859), 2026-12-22. It applies
[G-13](guests-and-networks.md#g-13) in the slice scope of [AUD-25](guests-and-networks.md#aud-25): a bounded
gain in skill, capacity, cost and income, and consequences for guests' later choices. It also applies
[G-02](guests-and-networks.md#g-02) (individual wants), [G-06](guests-and-networks.md#g-06) (destination
routing), [G-08](guests-and-networks.md#g-08) (imperfect information) and [E-03](economy.md#e-03) (passes
belong to the resort; a lesson is sold separately). Every number is an [EXP-05 / EXP-07](../OPEN_QUESTIONS.md)
placeholder in `Assets/Content/SkiSchool.olocontent`
([schema](../validation/content-definitions.md#skischoolmodel)); nothing here is human-playtested.

**A guest who wants to ski harder runs than it can, and thinks the price is worth it, takes one lesson a day at a
ski school. It leaves with a bounded amount more skill, and because skill is what every later choice reads, it
then rides other lifts and skis other runs.** Code: `Source/Kestrel/SkiSchool/` (`KestrelSkiSchool.h` is the API).

Not in it (AUD-25): individual instructors, course levels, groups of friends, lessons over several days, and
progression of returning guests.

## Switching it on

Research *Ski school* (`kestrel.tech.ski_school`), place the building. It is open at once and starts with the
content's default number of instructors. **Without an open school that has an instructor, nothing in the resort changes**:
guests consider no lesson, no random number is drawn and no money moves
(`KestrelSkiSchool.WithoutAStaffedSchoolTheGuestsDayIsUnchanged`). The First Descent and First Business labs
build no school.

## Who takes a lesson

At every decision a guest who is staying (not hungry, cold or tired) asks, without a random draw:

- **skill**: is it below the skill ceiling (700)? Its *need* is how far below, as a share of the ceiling;
- **wish**: how much harder than its skill does it like its runs (`Challenge`, -150 to +150)? Its *want* is that on
  a scale from 0 to 100 %;
- **price**: a lesson is worth `LessonWorth` × want × need to it. It takes one when the price is at most that;
- **money**: the price is in its remaining budget;
- **time**: the lesson ends before the lifts close, with a way home from the school ([G-05](guests-and-networks.md#g-05)).

A guest who wants a lesson skis to the nearest ski school by runs that are open to it (with a
[ski patrol](patrol.md#opening-sweeps), swept ones) and that it may ski, the way a hungry one goes to lunch
([guests](guests.md#needs-and-breaks)), and pays when it starts. A school serves every open node
within 80 m. A shut school, one without an instructor and one on bare ground say so on the board, so nobody sets off for
them, and they hide no school farther away; nor does one the guest would not get home from in time. Whether a place is
free shows only at the school. **A guest who finds every place taken skis on**, and joins a class later only at a
school it passes that has a place. That keeps a full school from pulling the same people back all day.

## Places, instructors and money

| rule | value now |
|---|---|
| places at a school | instructors × 8 pupils |
| instructors at a school | 2 when it opens, 0 to 6; a count, nobody is an individual |
| a lesson | 60 minutes, starting when the pupil arrives |
| lesson price | 3 until the player sets it; one price for the resort |
| an instructor's wage | 6 an hour, for every hour of the operating day the school is open, with pupils or without |

Fewer instructors than classes in progress end no lesson: those pupils finish and nobody joins. Closing or
demolishing the school does the same. The takings post to `SkiSchool` revenue and the wages to `Wages` in the tick they
arise ([ledger](ledger.md#rules)). A refused posting stays owed (`UnpostedIncome`, `UnpostedWages`), is
logged once, is retried every tick, and holds the month's close until it succeeds.

## What a lesson gives

`MaxSkillGain` (120 of 1000 points) to a first-day skier, falling evenly to nothing at the ceiling, which no lesson
passes. **The snow decides the rest**: powder and packed snow teach in full; ice, crud, slush and wet snow give 60 %; a school
on bare ground does not teach. The snow is the snowpack's column at the school when the lesson starts; a world
without a snowpack counts as packed snow. The gain is fixed then and added when the lesson ends, with 30 points of mood.

A lesson raises the class of run a guest may ski by at most one, never from blue to black: the module cuts a gain that
would, whatever the content's numbers. The guest then chooses its
next lift afresh. From there everything follows from rules that already existed: which ranks are safe for it, which
fit it best, its speed, its crash risk and how well it loads lifts.

A pupil stands outdoors: hunger and cold go on ([needs](guests.md#needs-and-breaks)).

## Commands

| command | payload | does |
|---|---|---|
| `Kestrel.SetLessonPrice` | price, minor units | the lesson price at every school, 0 to 1,000,000 |
| `Kestrel.SetSkiSchoolInstructors` | building, instructors | staffs one school, 0 to the content's `MaxInstructors`. Refused for a building that is not a standing ski school |

## State views

`Kestrel.SkiSchool`, one row (none when the content has no `SkiSchoolModel`): `LessonPrice`, `DefaultPrice`, `HourlyWage`,
`LessonMinutes`, `GroupSize`, `MaxInstructors`, `SkillCeiling`, `Learning`, `LessonsToday`, `LearnedToday`,
`NoPlaceToday` (guests who came and never got a place), `PromotedToday` (guests who may ski a harder class of run since their lesson),
`AverageGain`, `IncomeToday`, `WagesToday`, `UnpostedIncome`, `UnpostedWages`.

`Kestrel.SkiSchools`, one row per standing school in ID order: `Id`, `State` (teaching, not open, no instructors, no snow, after
hours), `Instructors`, `Places`, `Learning`, `LessonsToday`, `NoPlaceToday`, `PromotedToday`, `IncomeToday`.

**The school's panel** says how many places are taken or why nobody teaches, today's lessons and income, and the one thing to
know next: guests who found no place, with what helps (another instructor, or another school once this one has the most it
employs), else pupils who can now ski harder runs. Two buttons set the price and the
instructors, each naming what is set and what a click sets. The build tool says before the player pays whether guests
can reach the site. The resort's panel counts today's lessons once there are any, with what they changed: the average skill gained,
and how many guests are ready for harder runs (`Lessons 43, skill +96, 5 ready for harder runs`).

## Save and digest

`KestrelSkiSchoolComponent` is a save block (format 1): the price and whether the player set it, each school's
instructors, today's pupils (guest, school, paid, skill before, gain, place, state), the unposted money, the wage remainder
and today's wages. The pupils are emptied at midnight. A block from another format, or one this module could not have
written (a price or place out of range, a gain that no valid content gives at that skill, pupils out of order, two in one place), refuses the load
([D-6](time-and-history.md#d-6)). Which schools stand comes from the construction records, and all
counts from the pupils. The digest section `Kestrel.SkiSchool`
([definition](../validation/deterministic-core.md#the-state-digest)) covers the same fields. The guest itself is in the
`Learning` activity until its lesson ends.

## On screen

Presentation only ([G-17](guests-and-networks.md#g-17)). Code: `Source/Kestrel/Presentation/SkiClass.h`. Pupils
practise in groups of eight on the gentlest ground beside or behind the school, clear of the way to its node, of [roads, pistes and buildings](guests.md#where-nobody-stands) and of every lift with its line and
its queue, the nearest first, up to some 110 m away. Clear of trees too, and of the classes of the schools before it.
A group without such a place has its lesson inside and is not drawn; the school's panel and the [problems](problems.md) say so. They stand
in a line across the slope, snowplough 14 m down one after another, then side-step back up together, ski by ski (`SideStep`), in 30 s. **While a school is placed**, the ground its first classes would use is marked with a string and stakes, and the tool's card says
"Practice meadow found" or "No free meadow within 110 m: lessons cannot be held outside"; the school may be built either way.
A school that is selected marks its meadow as well. Both come from the search the lessons use (`SkiClass::Find`, asked through
`GuestCrowd::MeadowFor` as if the school stood and every queue went round it), so they cannot disagree. The place a
pupil holds fixes its lane for the whole lesson, so nobody jumps when others come and go. A pupil steps over from where it
stood by the lift, waits at the top of its lane for its turn, and steps back before the lesson ends (`SkiClass::Visit`). The clips run in real time
like the rest of the [crowd](guests.md#on-screen). The building is `kestrel.building.ski_school`'s stand-in model
([asset catalogue](../content/asset-catalogue.md)).

Every class with pupils in it has its instructor (`GuestCrowd::MapInstructor`): the
[Instructor body](../../Assets/Models/People/README.md) stands beside the outermost lane, skis across the slope, shows the plough, points
at a pupil and waves them on (`Instruct`), then watches for a while. One stands there for as many pupils as `GroupSize` gives an
instructor, but never two beside the same eight lanes, whatever the group size. A school without a class in progress shows nobody. Pointed at, they read `Ski instructor`, `Teaches a class` (`PeopleAt`). The lesson has no sound yet (#1756 brings the resort's sounds).

## Evidence

`KestrelSkiSchool.*` holds the rules, `KestrelSkiClass.*` the class on screen, and the `Guests` scenario of `KestrelReplayTest`
replays a day with a school at every speed, budget and camera. The [ski school
lab](../validation/headless-fixture.md#ski-school-lab) measures uptake and the skill distribution over a day at slice scale.
