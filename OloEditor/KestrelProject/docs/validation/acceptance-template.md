# Gameplay feature acceptance template

Status: adopted 2026-11-27 as the design-acceptance block for KESTREL gameplay work. A gameplay task's `HANDOVER.md` carries it as *Design context* (written by `/start-work` §5a) and its PR body as *Design validation* (task loop Phase 4); the [agent guide](../AGENT_GUIDE.md#the-design-acceptance-block) says when a task counts as gameplay work. It does not change the repository's GitHub issue templates.

- Design references: stable decision IDs and relevant specifications; check latest dispositions.
- Player experience and hypothesis: what action/decision should be enjoyable, understandable and meaningful? A new player-facing feature also answers three questions, one line each:
  1. What does the player see and hear right away? ([D-22](../VISION.md#d-22))
  2. How do they learn it without reading? ([D-23](../experience/advisors-and-onboarding.md#d-23))
  3. How does it make the snow or the mountain matter? ([D-21](../VISION.md#d-21)) If it does not, say so and why.
- Scope/checkpoint: current playable capability; distinguish future full-game goals and existing milestone.
- Interactions/invariants: authoritative state, commands, cost/rights, time, RNG, ownership, saves, mod versions, accessibility.
- Technical acceptance: functional/regression/invariant tests, performance on representative hardware, save/load, headless equivalence where relevant.
- Player-facing acceptance: responsive intuitive controls, causal explanation, visuals/audio, localization/readability, encyclopedia accuracy.
- Validation plan: lab/fixture, seeds/build, human playtest question, telemetry/feedback with consent, retest after change.
- Evidence: actual results and limitations; never claim human testing from an agent run.
- Status: technical (proposed/implemented/verified); design (not ready/playtest-ready/human-tested/design-validated/revision required).
- Outstanding risks, assumptions and owner approval needed for changed design.

This template is the integration mechanism for V-01, V-02, V-16, V-17, AUD-18 and AUD-19. It was proposed in the v1.0 draft package and adopted with the agent workflow; the ten fields are unchanged from that proposal, and the three questions in the second field are an owner decision of 2026-12-22.
