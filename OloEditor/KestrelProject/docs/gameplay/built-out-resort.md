# When the resort is full: why start another winter

Status: **proposal, not approved** (#2181, 2026-12-22). The owner has not chosen anything here, no decision record
changes, and nothing is built because of this page. Each idea names the decisions it rests on, and what conflicts with
one is listed under [conflicts](#conflicts-with-decisions). People, places and figures in the evenings are invented
unless a source is named. Enjoyment is not claimed: only a human playtest can show it ([V-16](../validation/automated-balancing.md#v-16)).

**A resort is full when no good line and no level spot at the village is free. From then on every build is a swap,
and the scarce thing is no longer money but snow, ground and the patience of guests.**

## What takes the place of levels

KESTREL has no resort levels ([P-01](progression-and-research.md#p-01), [P-02](progression-and-research.md#p-02)). A
resort's stage is instead what limits it now:

| Stage | The limit | The question the player asks |
|---|---|---|
| Founding | money | What can I afford? |
| Growing | capacity | Where is the queue? |
| **Full** | **snow, ground, patience** | **What do I give up for it?** |

Nothing is unlocked by reaching a stage, and a resort can be full with ten lifts or with fifty
([P-13](progression-and-research.md#p-13)). A full resort may stay as it is and earn money
([P-09](progression-and-research.md#p-09)). This page is about giving a player who wants more a reason to want it.

## What stands still today

Read from the code and content on master at ce403998f, not measured yet. The [five-year run](#plan-five-years-alone)
is meant to confirm or refute it.

| Thing | Today | Where |
|---|---|---|
| Weather | changes: temperature and precipitation of each climate year are drawn anew on 1 May, precipitation by up to 48 % either way | [Slice Valley weather](../validation/climate-weather.md#gameplay-and-presentation) |
| Snow on a run | changes with every descent, storm and night shift | [snowpack](snowpack.md#traffic-and-inspection) |
| Guests on offer | the same base of 480 a day (times `MarketPercent`) in every year | `BaseDailyCandidates`, [Economy.olocontent](../../Assets/Content/Economy.olocontent) |
| What more lifts bring | the capacity bonus is full at 600 riders an hour for an ability band, which is one rope tow | `CapacityReferenceRidersPerHour`, same file |
| What good snow brings | demand reads the average over the whole map and is satisfied at 100 mm of water. It never looks at the runs | `EvaluateSnowModifier` in `KestrelEconomy.cpp` |
| Guests' wishes | drawn from the same ranges in 1950 and 1965; ten minutes of queue are tolerated in every year | `Guests::Tuning` in `KestrelGuests.h` |
| Inventions | the last technology becomes available in 1963; all of them together cost 100,300 | [TechTree.olocontent](../../Assets/Content/TechTree.olocontent) |
| Prices and wages | constant; inflation ([E-13](economy.md#e-13)) is not modelled | [ledger](ledger.md#books) |
| Lifts and buildings | never age or break down. Only their book value falls, over 20 years | [ledger](ledger.md#depreciation), #1864 |
| The season | 15 December to 15 April in every year, whatever the snow | [simulation clock](../validation/simulation-clock.md#the-calendar) |
| Memory | each day is kept for 400 days; guests are forgotten when they leave, and only their number returns | [economy](economy.md#native-module-contract-1751) |

So the snow already lives, but the business and the people around it do not answer to it year after year.

## Three evenings

Each evening is two hours. At the hoped pace of about an hour a year ([T-02](time-and-history.md#t-02)) that is two
winters. *Today* says whether the game can do it now.

### 1955: the chair needs somebody's place

14 lifts, 24 runs, about 3,000 guests on a good Saturday, three roller depots.

**Hour one, May 1955 to April 1956**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 21:00 | The winter page: 34 minutes of queue at the Larch Meadow tow on the worst day. Single chairlifts can be researched since January | Pay 15,000 now, or queue one more winter | research built, page not |
| 21:10 | The Nordkar, a bowl with a headwall too steep for a T-bar (60 %) but not for a chair (90 %). The run around it has 55 % | Start in the village: the first tow must go. At the ticket office: everybody walks further. Halfway up: few people get there, and its snow lasts | built, except that village ground is limited only by footprints |
| 21:25 | The tow in the hand, looking for a new slope | Shaded side: snow until April, no sun after one o'clock. Sunny shoulder: full terrace, bare in March | snow by slope built, guests do not feel the sun |
| 21:35 | December, 25 cm of snow. Four crews pack about 16 km a night; there are 40 | Which runs get the base, and which stay rough until the next snowfall | built |
| 21:45 | January. A storm ends on Thursday night, wind is forecast for Friday | Open the bowl for 300 locals, or hold it for Saturday and risk the wind | closing and drift built; powder does not last that long |
| 21:55 | The third storm of the winter | Make it a standing order: hold steep runs until the weekend | not built |

**Hour two, May 1956 to April 1957**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 22:00 | The winter page again, now with two winters side by side | An aim for next winter ("no queue over 20 minutes"), or none | not built |
| 22:15 | Christmas week, and more people than the lifts can carry | Sell fewer passes, raise the price, or open the thin second run and wear it to the ground | price built, limit not |
| 22:30 | March. The sunny shoulder is slush by noon | Close it at one and keep it until Easter, or let it go | by hand |
| 22:45 | The research list shows double chairs for 1958 | Save for one, or build the restaurant now | built |
| 22:55 | May: the best day in five winters was the Saturday of the held bowl | Could three of those be had next year? | not built |

### 1960: the better lift makes the worse run

25 lifts, 45 runs, about 8,000 guests, five roller depots.

**Hour one, May 1959 to April 1960**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 21:00 | 40 minutes of queue at the Nordkar chair | A double chair (880 an hour, about 150,000 for 1,200 m), a second single beside it (needs ground), or leave the queue as the bowl's protection | built |
| 21:15 | January. No queue, but ice by eleven and the third call for the patrol | Run half the chairs, sell fewer passes on Saturdays, or draw people to the sunny side | wear, ice and crashes built; half load and limit not |
| 21:30 | A free day in the diary for the Nordkar race | End of January: hard snow, but the busiest weeks. March: an empty resort, but soft snow | not built |
| 21:45 | Race week. 40 cm of new snow two days before | All crews for two nights, a lower start, or a week's delay | not built |
| 21:55 | Number 14, Lisi, a pupil of the resort's ski school in 1952, comes fourth, three tenths behind | none: this is the moment the winter was for | not built |

**Hour two, May 1960 to April 1961**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 22:00 | The winter page: the run's record is 2:11.4 | Same race, a harder start, or no race | not built |
| 22:15 | The run under the double chair, 20 m wide between the trees | Widen it to 30 m: twice the descents before it turns to ice. But the shade goes with the trees | widening built, tree shade not |
| 22:30 | Machine groomers are announced for 1962. They work up to 60 %, rollers only to 40 %. The Nordkar run has 55 % | Live with two hard winters, or give the bowl back to 300 good skiers a day | built |
| 22:45 | Holiday Saturday, half past ten, sold out | Let 400 more in, or keep the snow for those who are there | not built |
| 22:55 | Three tenths, and a higher start if the snow allows it | Another winter? | not built |

### 1965: the old lift everybody loves

40 lifts, 70 runs, about 15,000 guests, many of them by car.

**Hour one, May 1964 to April 1965**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 21:00 | Guests now give up after ten minutes. In 1950 they waited thirty. Four lifts are over it | Which of the four first, and whose snow pays for it | not built |
| 21:15 | The first tow, two million riders old, breaks down for the third time | Overhaul it (600 an hour, the regulars stay), put a T-bar there (900 an hour), or free the ground | demolishing and building built, age not |
| 21:30 | A warm December, four cold nights in the forecast, water for two runs | The beginners' meadow that earns the money, or the run home that keeps the upper half open | built |
| 21:45 | The machine groomer can work the Nordkar run at last | Groom it for everyone, or leave it natural for those who come for it | built |
| 21:55 | A brown meadow at Christmas, and the full price on the board | Charge less, or be honest and dear | price built |

**Hour two, May 1965 to April 1966**

| Clock | On screen | The decision, and what each way costs | Today |
|---|---|---|---|
| 22:00 | Fifteen winters on one page | An aim, or none | not built |
| 22:10 | The neighbour behind the ridge offers a shared pass. That side has the sun in January, this side has the snow in April | Sign and share the takings, or stay alone | not built |
| 22:25 | Two ways for the link | The sunny saddle: short, but slush by three o'clock. The shaded gully: 900 m longer, and one more lift | terrain and snow built |
| 22:40 | November. The link is built and nobody has skied it | How many people may be on the far side at three o'clock | not built |
| 22:55 | The first morning with two valleys is three weeks away | Another winter? | not built |

**A typical hour in a full resort** is then about a third plan (May to November), half winter, and the rest looking
back, with a real decision every four to five minutes. That rhythm is a target to test, not a finding.

## The seven ideas

Every idea answers the owner's [three questions](../AGENT_GUIDE.md#the-design-acceptance-block) for new features.
Checkpoints are those of the [checkpoint plan](../validation/production-checkpoints.md#design-contract).

### 1. The snow carries only so many people

A full resort's real capacity is what its snow survives. A stronger lift brings more people onto the same run.

- **Decides in an hour:** which runs to hold, pack, leave natural or give up, and how many passes to sell.
- **Right away:** tracks fill the bowl; during the morning it turns from white to shining.
- **Without reading:** the first Saturday after a new chair shows it.
- **Snow or mountain:** it is the snow.
- **Exists:** on a run at least 30 m wide powder is gone after 50 descents, the surface is cut up after 250 and ice after
  800, once the fresh layer is gone; at 20 m half as many, at 12 m a quarter. Ice raises the crash risk to six times that
  of packed snow. Crews, priorities, natural runs, closing a run and the snow map are there.
- **Smallest first version:** a saved full resort on the Friday after a storm. The player opens the bowl or holds it, and
  plays to Sunday. It needs a prepared save and the visible snow (#2165). *Then:* a daily pass limit; guests who weigh a
  run's snow (#2021); demand that reads the runs instead of the map's average; and cold, shaded powder that lasts two
  or three days. Now untouched, cold powder counts as packed after about 22 hours, because its density passes the limit (`Settle` in
  `Snowpack.cpp`, `Classify` in `KestrelSnowpack.cpp`).
- **Checkpoint:** the save on a Friday ([D-24](../validation/playtesting.md#d-24)), the rest in CP4.
- **Rests on:** [D-21](../VISION.md#d-21), [W-04](snow-and-weather.md#w-04), [W-05](snow-and-weather.md#w-05),
  [W-07](snow-and-weather.md#w-07), [E-04](economy.md#e-04), [G-08](guests-and-networks.md#g-08). Standing orders:
  [U-11](../experience/advisors-and-onboarding.md#u-11), [AUD-15](snow-and-weather.md#aud-15). *Question for the owner:*
  the pass limit and running a lift with half its chairs are new.

### 2. The years pass

The resort does not get worse. The time around it moves on, the same for everyone and announced a year ahead.

- **Decides in an hour:** keep, overhaul, replace or remove a lift, and in which order.
- **Right away:** a plate at the station (built 1950, two million riders), a rougher motor, a repair crew on the mast.
- **Without reading:** the old lift stops with people on it, and the new one beside it does not.
- **Snow or mountain:** a slow old lift protects its run; replacing it spends the snow.
- **Exists:** technologies by year, four lift types with different strengths, demolishing a lift and building another.
  A lift cannot be [replaced in one step](construction-transactions.md#commands) yet.
- **Smallest first version:** the plate, a chance of breakdown that grows with age and use, an overhaul that resets it,
  and one figure a year for how long guests queue without complaint. *Then:* a market that grows by year.
- **Checkpoint:** CP4, with maintenance and breakdowns (#1856, #1864).
- **Rests on:** [T-07](time-and-history.md#t-07), [E-06](economy.md#e-06), [P-07](progression-and-research.md#p-07),
  [P-14](progression-and-research.md#p-14). *Question for the owner:* rising expectations, see
  [conflicts](#conflicts-with-decisions).

### 3. Race week

One date a year that the whole winter leads to, if the player wants it.

- **Decides in an hour:** the run, the date, the start height, and which other runs go without crews.
- **Right away:** a banner, a crowd at the finish, a clock.
- **Without reading:** a racer falls where the snow is soft.
- **Snow or mountain:** racers need the hard snow that holiday guests dislike.
- **Exists:** runs with length and grade, snow by place, crews, individual skill and speed.
- **Smallest first version:** a village race. The player picks a run and a day; the run is shut for two days; thirty guests
  start one by one; each time follows from skill and from the snow they meet; the best time stays on a board at the start.
- **Checkpoint:** after CP5. In the slice only if the owner wants it.
- **Rests on:** [S-06](scenarios-and-events.md#s-06), [S-08](scenarios-and-events.md#s-08) to
  [S-10](scenarios-and-events.md#s-10), [P-12](progression-and-research.md#p-12), [D-009](../VISION.md#d-009). Bids against
  other resorts ([S-07](scenarios-and-events.md#s-07)) come with rivals.
- **Needs first:** crews on foot that can work a steep race run. Today they stop at 25 %, rollers at 40 %.

### 4. Faces you know

About thirty regulars among thousands, so that a change to the resort is a change to somebody.

- **Decides in an hour:** whether a change is worth what it costs people the player recognises.
- **Right away:** a bright hat in the queue, a wave at the usual place.
- **Without reading:** the same hat, in the same week, on the same run.
- **Snow or mountain:** each has a favourite run and a favourite snow.
- **Exists:** individuals with skill, wishes and mood; satisfied guests return as a number.
- **Smallest first version:** thirty saved guests with a name, a hat, a favourite run and a week. A click shows their
  winters here. They stay away when their run is gone, and say why. *Later:* a pupil of the ski school who grows up.
- **Checkpoint:** CP5. Growing up comes after the slice.
- **Rests on:** [G-12](guests-and-networks.md#g-12) (returning visitors and favourites are desired, their number is to be
  measured), [G-02](guests-and-networks.md#g-02). *Question for the owner:* ageing and leaving.

### 5. The winter book

One page each May that gives the winter an ending and the next one a subject.

- **Decides in an hour:** one aim, or none; which weak point to rebuild.
- **Right away:** the page opens on the last day, with a picture of the best one.
- **Without reading:** this winter's bar stands beside all earlier ones.
- **Snow or mountain:** powder days held, ice hours and the last day with snow stand beside the money.
- **Exists:** the ledger's years, 400 days of guests, takings and main complaint; six reputations are written (#1860).
- **Smallest first version:** five figures, three records of the resort, one aim. Reaching it is written in the book
  and earns nothing else.
- **Checkpoint:** CP5, as the year's result that #2179 already asks for.
- **Rests on:** [P-15](progression-and-research.md#p-15), [P-02](progression-and-research.md#p-02) (milestones recognise),
  [P-10](progression-and-research.md#p-10), [U-20](../experience/UX.md#u-20).

### 6. Sun for people, shade for snow

Beauty that the mountain decides, so that it cannot be bought by the piece.

- **Decides in an hour:** where the hut goes, which trees stay, what stands in the view.
- **Right away:** deck chairs fill when the sun arrives and empty when the ridge's shadow comes.
- **Without reading:** people move with the sun.
- **Snow or mountain:** the sunny spot feeds guests and eats the run in front of it.
- **Exists:** the sun's position by the hour, and melt by slope and aspect. The shadow of a ridge is not calculated.
- **Smallest first version:** the build tool shows a hut's hours of sun on this date, ridge shadow included, and guests rest
  longer and happier in it. *Then:* what can be seen from the terrace.
- **Checkpoint:** CP5.
- **Rests on:** [W-01](geography.md#w-01), [G-02](guests-and-networks.md#g-02), [U-01](../experience/art-direction.md#u-01),
  [A-17](empire-and-acquisitions.md#a-17) (no arbitrary cosmetic bonuses). #2021 waits for a definition of scenery; this
  would be one. *Question for the owner:* whether sun and view are that definition.

### 7. Over the ridge

A second slope with the opposite weakness, first by contract, later by purchase.

- **Decides in an hour:** where the link runs, how the takings are shared, when the last ride back leaves.
- **Right away:** strangers with the other valley's pass come over the ridge.
- **Without reading:** the link melts, and the bus fills.
- **Snow or mountain:** the link is worth what its snow is at three o'clock.
- **Exists:** the network, safe returns ([G-05](guests-and-networks.md#g-05), [G-14](guests-and-networks.md#g-14)).
- **Smallest first version:** one neighbour on the same map who runs a fixed resort, one link, one shared pass. No bids, no
  rival who builds. *Then:* buying a run-down resort.
- **Checkpoint:** after the slice.
- **Rests on:** [A-01](empire-and-acquisitions.md#a-01), [A-03](empire-and-acquisitions.md#a-03) to
  [A-07](empire-and-acquisitions.md#a-07), [D-003](../VISION.md#d-003), [D-004](../VISION.md#d-004),
  [A-18a](empire-and-acquisitions.md#a-18a) (staying with one resort is equally valid).

## Recommendation

**Build number 1 first.** It turns "full" from an end into a puzzle, it is the game's main hook, most of it exists, and the
others lean on it: a race needs hard snow, a slow old lift protects its run, a terrace competes with the piste. Number 5
comes second, because it is small and gives each winter an ending. For the slice: 1, 2 and 5, and 6 if there is time.

**The 23:00 test** (an agent's guess, no playtest): would a player start one more winter because of it?

| Idea | Alone? | Why |
|---|---|---|
| 1 Snow | yes | Last winter's mistake is visible, and the cure is a different plan for the next one |
| 2 Years | in some years | Strong when a machine arrives or a lift dies, quiet in between |
| 3 Race | yes | It has a date, a result and a reason to try again |
| 4 Faces | yes, after some winters | It needs time before anybody matters |
| 5 Book | no | A page cannot be more interesting than the winter it describes |
| 6 Sun | no | A good building decision, not a reason to come back |
| 7 Ridge | yes | A new half of the mountain is waiting |

If number 1 fails its Friday playtest, the order has to be thought through again: 3 and 6 lose half their point without it.

**Left out on purpose:** stars or levels that unlock things (P-01), tasks with rewards (P-12), disasters that destroy work
([W-16](snow-and-weather.md#w-16)), points for decoration (A-17), speculative technology
([P-11](progression-and-research.md#p-11) leaves it open), new timers ([T-05](time-and-history.md#t-05)), and simply more
land, which postpones the question. **Nothing punishes stopping** ([P-23](progression-and-research.md#p-23)): time does not
pass while the game is closed, no aim expires, and a resort left alone stays in the black. It becomes old-fashioned and
keeps the guests who like it that way.

## Conflicts with decisions

| Idea | Decision | The conflict | Proposal |
|---|---|---|---|
| 2: guests want more every year | [P-09](progression-and-research.md#p-09): no automatic escalation to punish success | A perfect resort falls behind without a mistake | Tie it to the calendar, not to success; the same for every resort; announced a year ahead; never enough to ruin a resort that does nothing. The owner decides whether that is still P-09 |
| 4: a pupil who grows up | [AUD-25](guests-and-networks.md#aud-25): progression of returning guests is later work | Not in the slice | Regulars without progression first |
| 3 and 7 | [north star](../../../../docs/process/north-star.md): events are not in the slice's plan, and several resorts are named as outside it | Scope | After the slice, unless the owner moves the race |
| 3: racers, gates, banner | [asset catalogue](../content/asset-catalogue.md#piste-furniture): race gates are P3, "later" | Assets | Raise the priority only with the race |
| 5: an aim for next winter | [P-03](progression-and-research.md#p-03): no project commitments; P-12: no quest grind | It could grow into either | One sentence, no contract, no reward, may stay empty |
| 1 and 4: reputation of a full resort | [G-03](guests-and-networks.md#g-03): guests do not choose by a single score | Beauty or snow must not enter demand through the stars | They work only through what guests live through |
| all: ground as a limit | [C-06](construction.md#c-06): land rights are open | The slice has no land rights, so "full" comes only from terrain and footprints | Enough for the slice; rights would sharpen it later |

## How other work feeds this

| Issue | What it brings to a full resort |
|---|---|
| #1860 reputation | Six categories with named causes: the figures of the winter book, and goals that are not size |
| #1857 patrol | Makes ice a cost one can see: injured guests, the wait for help, runs that open late after their sweep |
| #1859 ski school | Beginners become guests for the steep side, so a good school moves part of the crowd uphill. Later: a pupil who grows up |
| #2179 the year | Gives May to November its purpose, and asks for the year's result on one page: the winter book |
| #2170 make it react | The first response to a held bowl, a sold-out sign, an old motor |
| #2165, #2021 | Snow that can be seen, and guests who care about it. Number 1 needs both |
| #1856, #1864 | Maintenance and breakdowns: the ground of number 2 |
| #2178 bulk actions | Without it 40 lifts are a chore, and standing orders have no groups to act on |

<a id="plan-five-years-alone"></a>

## Plan: five years alone

**Question:** a full resort is left alone for five years. What stops changing, and in which year? This is text only; the
code comes later. It is technical evidence about the simulation, never about fun.

### Worlds

1. **The mountain.** Slice Valley, because only it has snow. A script builds the resort through the game's own commands on
   the first morning: at least 12 lifts of all four types, 25 runs, three restaurants, three depots, every run with a night
   order. A refused command stops the run. `MarketPercent` is set once in a short trial so that February Saturdays queue,
   and then frozen.
2. **The region.** The [First Business region](../validation/headless-fixture.md#first-business-lab) with 64 lift groups and
   20,000 guests at once. It has no snow field, so it answers only for guests and money. It exists, so it runs first.

Both run from 1 November 1959 to 1 November 1964: 1,827 days, 43,848 hourly steps, five winters. That is after the last
lift type (1958) and across the last inventions (1962 and 1963).

### Arms, on the same seeds

| Arm | What happens after the first morning | Why |
|---|---|---|
| **Alone** | nothing | the question |
| **Cared for** | a fixed script each May: research what is new, two T-bars make way for double chairs in 1960, machine groomers in 1962, guns on two runs in 1963, night orders follow the worst run | shows whether playing makes a difference at all |
| **Control** | as *Alone*, but the day pass costs one unit more every May from 1961 | every measure of guests and money must report this as a change. If it does not, the run proves nothing |

Ten seeds to begin with. The first season's CPU time decides whether more fit into a night.

### What is measured, per winter

| Group | Measures |
|---|---|
| Guests | on offer, came, stayed at home, returning, season passes |
| Queues | per lift: average wait, days over ten minutes; which lift is worst, and whether that ever changes |
| Snow | descents on powder, packed, cut-up and icy snow by month; the hour the first run turns to ice; days a run was bare; the worst run |
| Mood | satisfaction, main complaint by month, crashes; the six reputations once #1860 is merged |
| Money | takings, running costs, result, cash; cash divided by the price of a 1,200 m double chair, to show money that has nowhere to go |
| News | technologies that became available, alerts, and the last date on which anything became possible that was not possible before |
| Wear | breakdowns and repairs. Zero is a finding |

### How a measure is judged

Fit one slope per seed over its five winters, in per cent of the measure's mean a year. Take the mean slope over the seeds
with its 95 % interval.

- **Moving:** the whole interval lies outside 1 % a year in either direction.
- **Weather only:** the whole interval lies inside it, and the winters of one seed typically differ by more than 5 %.
- **Still:** the whole interval lies inside it, and they differ by less.
- **Undecided:** the interval crosses the 1 % line. Add seeds. It is never reported as still.

The report is one table (measure by year, with its verdict), the best and the worst winter side by side, and one paragraph
in plain words.

### What I expect, written down before the run

| Measure | Expected in *Alone* | Because |
|---|---|---|
| Guests on offer | still, apart from the calendar and the returning guests of the first winter | the base is a constant |
| Guests who came | weather only, and little of it after the first good snow | the snow bonus is full at 100 mm of water |
| Worst lift, main complaint | still | the same crowd meets the same lifts |
| Snow | weather only | drawn anew each May |
| Cash | moving, in a straight line upwards | nothing to spend it on, nothing gets dearer |
| News | 1962 and 1963, then nothing | the research list ends |
| Wear | still, at zero | not built |

If this holds, the only thing that differs between the third and the fifth winter is the weather, and the business hardly
feels it. If it does not hold, this page has to be corrected first.

### Traps to avoid

- The day log keeps 400 days, and the First Business audit expects every day since the start, so it fails in the second
  year. Read the log out and audit once a year.
- The published month view covers 24 months. Use the ledger's yearly totals.
- The region fixture accepts start years from 1958 to 1965 only.
- Guests sample a run's snow at one point in its middle. Measure there, not over the whole run.
- Run each arm twice on one seed and require equal digests before believing any difference.

**Done when** the control is detected, every measure has a verdict and the expectations above are marked right or wrong.
The run is then repeated after each idea is built: its lines have to leave "still".

## Questions for the owner

1. Is "sold out" a win, or does turning people away feel like losing? (idea 1)
2. May guests become more demanding with the calendar, the same for all and announced? (idea 2, P-09)
3. Should regulars grow older and one day stop coming? (idea 4)
4. Does the village race belong in the slice or after it? (idea 3)
5. Which ideas go into the slice? Proposed: 1, 2 and 5, and 6 if there is time.

Follow-up issues are filed from the answers, not before.

## Human validation owed

The owner judges this page, then plays the first version of number 1 on a saved full resort. Watch first, ask afterwards
([V-11](../validation/playtesting.md#v-11)): what did you do with the bowl, and why? And at the end: did you want to see
the next Saturday?

See [decision index](../DECISIONS.md), [open questions](../OPEN_QUESTIONS.md) (EXP-05, EXP-06, EXP-08, EXP-20) and
[progression](progression-and-research.md).
