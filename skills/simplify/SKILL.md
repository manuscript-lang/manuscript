---
name: simplify
description: Simplify and shrink Manuscript code, APIs, docs and layers by deleting duplicated behavior, unnecessary work and special cases. Use for "simplify", "cut code", "consolidate" and cleanup requests.
---

# Simplify

Chinmay's words: "identify duplicate code, confusing layers, and sort them out. Make sure everything is as optimal as possible, functionally correct and easy to follow"; "think in terms of well-defined layers, not large monoliths"; "get rid of unnecessary code, merge duplicates, simplify the code base significantly." Smaller code serves speed and safety, so it must not cost either.

1. **Scope.** With no area named, simplify the current task's changes. For a broad ask, survey the area first and give each area its own thread. Read [manuscript-change](../manuscript-change/SKILL.md), the [cleanup lessons](../../design/wiki/repository/repository-cleanup-must-remove-duplicated-work-and-layers.md) and [architecture](../../documentation/contributing/architecture.md).
2. **Find it by tracing.** Follow one representative operation through callers and tests. Look for duplicated behavior (also across the LLVM and Cranelift backends), repeated traversal or conversion, forwarding layers, mixed responsibilities, special cases, unused code, scripts that should be `ms run` programs, and examples with needless prerequisites. Count lines (`make count-check`) so the cut is visible.
3. **Cut, do not rearrange.** Prefer deletion, direct calls and existing mechanisms. Give shared behavior one natural owner and add a layer only for a concrete contract. Splitting a file leaves duplicate work intact. Fewer rules to remember beats cleverness.
4. **Keep behavior.** Run the same observable cases before and after, compare generated output when lowering is unchanged, and measure speed or allocation when claiming a saving. A cut that slows programs or compile time is a loss: record it in the wiki and revert.
5. **Finish the removal.** Update consumers, delete superseded paths and docs, and search again to prove the old one is gone.
6. **User-visible language, stdlib, or CLI contract changes** need owner sign-off and a proposal ([language-design](../language-design/SKILL.md#writing-a-proposal)). Internal refactors, layer cleanups, and pass consolidations do not — document the design and alternatives in the PR body.
7. **Report** what disappeared (two implementations became one, N lines gone), the checks, and the limits of what you inspected.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).
