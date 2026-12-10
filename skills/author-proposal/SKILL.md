---
name: author-proposal
description: Write a Manuscript design proposal grounded in the existing language, with checked syntax examples, touched components, and the smallest design that works.
---

# Author a proposal

Start from [TEMPLATE.md](../../design/proposals/TEMPLATE.md) (when one is required: [README](../../design/proposals/README.md)). Store it as `design/proposals/<kebab-name>.md`, shipped in its implementing PR and never alone ([AGENTS.md](../../AGENTS.md)). Follow [manuscript-change](../manuscript-change/SKILL.md) and [language-design](../language-design/SKILL.md). The default design adds no syntax, type or keyword; earn each addition.

## Learn the language first

- Read `extensions/agent-skill/SKILL.md`, the relevant `documentation/core-language/` pages, [architecture](../../documentation/contributing/architecture.md), and the wiki domain (`design/wiki/index.yml`).
- Find idioms with `ms search <words>` and copy the naming, argument order, errors and ownership style of the nearest `src/stdlib/*.ms`.
- Read earlier proposals for decisions and rejected ideas, not syntax; verify examples against the guide.
- Never contradict a stated user decision. Quote it in Status; if the design must reverse one, put it in Open questions.
- Do not import syntax from other languages. Reuse existing names; a new name is plain and says what it does.

## Write it (80 to 150 lines, past 180 split or cut)

One fact per bullet, bullets of one or two lines, exact file, function and type names. Label claims measured (command, commit, number), verified (`file:line`) or hypothesis.

1. **Metadata**: Status (Proposed, Approved, Implemented, Rejected, Withdrawn; date; commit; one-line skeptical review verdict), Authors, Implementation (PR or "not yet implemented").
2. **Summary**: problem, change, decision requested, in about 50 words.
3. **Motivation**: the observable failure or cost with one repro (10 lines or less) or measurement.
4. **Detailed design**: the rule, once, precisely enough for someone else to build it: `.ms` examples, ownership, error and cancellation semantics, lowering and runtime, diagnostics and tooling.
5. **Components touched**: a table of component, change and test.
6. **Alternatives considered**: do nothing, the smallest version, the real runner-up, with the evidence each lost.
7. **Stages** (if more than one, each green) and **Open questions** (only for user-visible changes, each with a recommendation).

Cut history of the idea, restated context (link instead), full programs where an excerpt works, implementation walkthroughs the code will show, and stage detail beyond its gating check. Once implemented, cut to Summary, Status and the non-obvious decisions, and move lessons to `design/wiki/`.

## Check, simplify, review

- Every `.ms` example passes `ms check` on current main (scratch project; stub added APIs as `fn` with placeholder bodies and mark them). A rejected example shows the real diagnostic. Needing unchecked syntax is a language change: say so in Summary and Open questions.
- List each new concept, name, flag, type, runtime entry point and pass; delete what an existing mechanism covers. Prefer one rule over two, a stdlib function over syntax, a smaller first stage. Keep platform parity.
- Have the skeptical reviewer in [AGENTS.md](../../AGENTS.md) read the file (not your conclusion), apply its changes, record the verdict, then reread for length and run `make repo-check` (keep `match` flat).
