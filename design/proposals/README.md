# Proposals

A proposal records a user-visible design decision before it ships: the problem, the rule, the evidence, and what lost. Start from [TEMPLATE.md](TEMPLATE.md); [language-design](../../skills/language-design/SKILL.md#writing-a-proposal) has the writing workflow.

## When one is required

- A language change: syntax, types, semantics, imports, interfaces, or the memory model.
- A breaking or user-visible standard-library API change (adding, renaming, or removing public names, or changing ownership).
- A user-visible tooling or CLI contract change.

Bug fixes, internal refactors, compiler passes, and docs do **not** need a proposal — document the design and alternatives in the PR body. (A proposal is still optional for a major internal architectural bet when writing down invariants first helps.)

## How

1. Copy `TEMPLATE.md` to `design/proposals/<kebab-name>.md`. Names are plain and describe the change; no numbers.
2. Ground it in the guide, stdlib, and past proposals; check every `.ms` example with `ms check`.
3. Open it in the implementing PR (never alone). Self-review it in the same thread against source, measurements, and the do-nothing case (do not spin up a separate review subagent). A change that alters the language or user-visible behavior waits for the owner's decision in Status before it merges.
4. Keep Status current: Proposed, Approved, Implemented, Rejected, or Withdrawn, with the date and commit. Update in place; no changelog.
5. Once implemented, move any durable non-obvious lessons to [`design/wiki/`](../wiki/index.md).

## What differs from Swift's template

- No review manager, forum threads, or ABI section; the review is the PR and the owner's decision.
- Added: fit with the memory model, agent ergonomics, measured benefit, and platform parity, because those decide Manuscript changes.
- Detailed design must be concrete enough to implement from: syntax, API, semantics, edge cases, lowering, diagnostics. Keep it concise — every line should change the decision or the build.
