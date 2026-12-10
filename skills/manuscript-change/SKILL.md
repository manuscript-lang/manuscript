---
name: manuscript-change
description: Default workflow for any Manuscript language, stdlib, runtime, compiler or tooling change or review: establish the contract, trace every surface it reaches, prove it with checks, and record lessons.
---

# Manuscript changes

Chinmay's words: "the user's latest direction wins"; "we need to fix the issues as well. All the bugs fixed need a test that prevents regression"; "remember this" (record it in the wiki). He wants root-cause fixes, evidence instead of assumption, and no new features during hardening.

1. **Read first.** The [wiki index](../../design/wiki/index.md), the domain pages for the touched paths ([routes](../../design/wiki/index.yml)), and the compiler, runtime and stdlib, or tooling checklist for each surface you reach. Use [language-design](../language-design/SKILL.md) for design choices and `ms search` before reading files or guessing signatures.
2. **Establish the contract.** Take the latest user direction and canonical design, compare with the checkout's source and tests, and state one small observable example (what source is accepted, rejected or behaves differently, and why). An old proposal is not an accepted rule. Report a material mismatch.
3. **Trace the change** through every surface it reaches: syntax, parsing, checking, lowering, both backends, runtime, diagnostics, formatting, LSP, examples, stdlib declarations, docs, conformance. For a removal, inventory syntax, helpers, natives, examples and generated artifacts and search again afterwards. For a rename, include diagnostics, editor metadata and links.
4. **Fix at the root** in the general layer; never special-case a name, op shape, benchmark or test. Keep C the target unless a task names ms1.
5. **Prove it.** Add a regression test at the layer that fails for the right reason. Run the checks that match (`ctest --preset ci`, lint, `make conform` for observable behavior, `make verify`) and report any that could not run. A review traces the same contract: passing tests do not show every surface changed.
6. **Record lessons.** When the work yields a correction or a decision, update the closest wiki page in place ([protocol](../../design/wiki/README.md)): short, one lesson, one reason, superseded advice deleted. Put prevention in the strongest home first (a test, a check, canonical docs). Skip it when there is nothing new.
7. **Report** what is implemented, what is a decision, and what remains.
