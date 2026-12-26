# Advisors, automation and onboarding

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

## Design contract

Advisors have recognizable personalities and responsibilities. They can disagree about investment priorities or risk appetite, never about the underlying facts. Explain causes and options, allow suppression and configurable interruption. Effective policy inheritance and overrides must be visible.

The tutorial must hook players immediately through building and opening a resort, then withdraw guidance; it is fully optional. Provide contextual teaching and a searchable encyclopedia. Generate factual values from authoritative definitions; reviewed prose and tested examples reduce documentation drift. Avoid long mandatory tutorials or simplified gameplay masquerading as accessibility.

## Decision records

<a id="u-10"></a>

### U-10

**Disposition:** Accepted.

Advisors have recognizable responsibilities and personalities; legitimate advice may conflict because priorities differ. Extensive suppression, disable and notification controls. Facts should remain consistent with simulation.

<a id="u-11"></a>

### U-11

**Disposition:** Accepted.

Policy templates and hierarchical overrides with visible inheritance and manual intervention.

<a id="u-12"></a>

### U-12

**Disposition:** Accepted; accuracy requirement.

Short optional playable onboarding, contextual advice and searchable in-game encyclopedia. Explicit owner concern: protect encyclopedia from becoming stale or incorrect.

<a id="d-23"></a>

### D-23

**Disposition:** Accepted (owner decision, 2026-12-22).

**Teach by doing.** Every new player-facing feature answers: *how does the player learn it without reading?* For example, the arm at a rope tow's station lies flat when the tow is stopped, slants during a test run and stands upright in service, so the player sees the state without a label ([built lines on screen](../gameplay/lift-tool.md#built-lines-on-screen)).

The tutorial, advisors and encyclopedia ([U-10](#u-10), [U-12](#u-12)) stay as optional help; a feature must not depend on them to be understood. Provenance: [owner decisions of 2026-12-22 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7948610341), item 3.

## The goals of a new game

A new game shows goals instead of a text about its first steps ([#2285](https://github.com/drsnuggles8/OloEngineBase/issues/2285), the owner's order of 2026-12-25). They say what to reach, never where to click, and one step opens after the other:

| Step | Goals | Done when |
|---|---|---|
| 1 | Build a lift 0/1 | a lift stands |
| 2 | Build a piste and open it 0/1, Test the lift and open it 0/1 | a piste and a lift are open |
| 3 | Build a ticket office 0/1 | an office stands. Its work comes with the [lift tickets](../gameplay/ticket-types.md); until then it is a lesson in building |
| 4 | Advance to the start of the season | the first ski season has begun |
| 5 | Give your guests something to eat 0/1 (owner, 2026-12-26) | guests come past an open hut or restaurant and get home |

- Nothing is locked. What was built before its step counts when the step opens.
- Undoing, demolishing or closing sets a count back while its step lasts. A step that is over stays over, with one exception: without a lift there is nothing to test, so step 2 without a lift is step 1 again.
- The title folds the list up and shows it again. A world that begins in its ski season has no goals.
- `Kestrel::Goals` (`Source/Kestrel/Goals/`) keeps the step and whether the list is folded. Both are saved and neither is digested: no rule reads them. The card is `GoalsCard` ([game UI](../../../../docs/guides/kestrel-game-ui.md)).

## Validation and acceptance (proposed test focus)

Test first-session comprehension, conflicting advisor priorities, warning suppression, override explanations and documentation consistency.

## Related design decisions

[S-18](../gameplay/scenarios-and-events.md#s-18), [AUD-09](../gameplay/progression-and-research.md#aud-09), [AUD-14](art-direction.md#aud-14), [AUD-15](../gameplay/snow-and-weather.md#aud-15), [V-06](../validation/playtesting.md#v-06)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
