---
name: bug-bash
description: Probe areas of Manuscript for real bugs in parallel, fix them at the root with regression tests, and keep going until nothing new turns up. Use for "bug bash", "hunt bugs", or hardening requests.
---

# Bug bash

Chinmay's words: "spin up 5 threads and see what's broken, incorrect or leaking memory and fix it, don't fix things that have an open PR or an issue filed already, continue until you don't find anything new." Hardening means no new features: "correctness, performance, API consistency and optimal code structure."

1. **Split the codebase** into areas (type checker, formatter, a stdlib module, a backend, the LSP, the build) and give each its own thread, so threads do not repeat work. Read [manuscript-change](../manuscript-change/SKILL.md) and the area's wiki checklist.
2. **Skip what is filed.** Search open issues and PRs first. An issue that does not make sense is closed, not built; confirm it is a real bug before fixing.
3. **Probe like an agent, then like a human.** Write small `.ms` programs against current `main`, aim at newer features and their boundaries (generics, ownership, `?`, `Closeable`, cancellation), and read the diagnostics as an agent would. Judge against the documented rule, not what the implementation happens to do. Also hunt wrong results, leaks and crashes: fuzz new decoders and parsers, run Debug and Release.
4. **Fix at the root.** No special case for a name, shape or test. When the same bug recurs, find the missing general mechanism and fix it once. Wrong output is a bug; so is a misleading or unhelpful diagnostic (it should say `cause; fix`).
5. **Every fix gets a regression test** at the layer that fails for the right reason ([testing wiki](../../design/wiki/testing-and-conformance/index.md)). Run `make conform` before pushing a global change. For a park, cleanup or close, run `ms run tools/cancel-sweep.ms -- <fixture>` ([how to read it](../../design/wiki/runtime/cancel-sweep-cancels-every-park.md)). Run and type-check every doc sample you touch.
6. **Compare against a reference** (published test vectors or a reference library; Python for answers, never timings), and keep the same failure the same error kind on every platform.
7. **Audit the round.** Read the round's merged PRs against the [root-cause rule](../../design/wiki/repository/fixes-address-the-root-cause-not-a-name-or-shape.md); file an issue ([create-pr](../create-pr/SKILL.md#issues)) for each patch-over or large design question. Do not guess at a language change; Chinmay decides those.
8. **Repeat** until a round finds nothing new, then report what was fixed, what held up, and which areas are not yet covered.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).
