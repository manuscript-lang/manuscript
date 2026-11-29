---
name: author-proposal
description: Write a Manuscript design proposal grounded in the existing language, with checked syntax examples, touched components, and the smallest design that works.
---

# Author a proposal

Use whenever you write or revise a design proposal. Start from [TEMPLATE.md](../../design/proposals/TEMPLATE.md) (when a proposal is required: [README](../../design/proposals/README.md)). Store it in the repo as `design/proposals/<kebab-name>.md` (shipped in its implementing PR, never as a proposal-only PR per [AGENTS.md](../../AGENTS.md)); update it in place and record the decision in Status. This includes the short proposal AGENTS.md requires before a cross-package change. Follow [manuscript-change](../manuscript-change/SKILL.md) and [language-design](../language-design/SKILL.md).

The default design is no new syntax, no new type, and no new keyword. Earn each addition.

## Step 1: learn the language before designing

Do this before writing any section. A proposal that invents syntax or names without it is rejected.

- Read `extensions/agent-skill/SKILL.md` and the relevant pages in `documentation/core-language/` (types, functions, control flow, errors, modules, cleanup) and `documentation/glossary.md`.
- Read [architecture](../../documentation/contributing/architecture.md) for the pipeline, ABI, and recorded decisions, and `design/wiki/` for the domain (see `design/wiki/index.yml`).
- Find existing idioms with `ms search <words>` and read the nearest `src/stdlib/*.ms` modules. Copy their naming, argument order, error handling, and ownership style.
- Read `design/proposals/` for decisions already made (names, direction, rejected ideas). A past proposal is a record of decisions, not a source of syntax; verify anything it shows against the guide.
- Never contradict a stated user decision (spelling, casing, names, scope). Quote the decision in Status; if the design needs to reverse one, put it in Open questions, do not assume.
- Do not import syntax from other languages (guards, tuples, records, static methods, lowercase generics, and so on). If Manuscript lacks a construct, the design works without it or proposes it as its own explicit, justified language change.
- Reuse existing names. A new name must be plain and say what it does; avoid metaphors and paired terms that need explaining (near/far).

## Step 2: write it

Target 80 to 150 lines, most of it the Design section; past 180, split or cut. Every line must change the decision or tell the implementer what to build. Technical and scannable: one fact per bullet, bullets of one or two lines, no paragraph over two sentences. Name files, functions, and types exactly. Label claims as measured (command, commit, number), verified (`file:line`), or hypothesis.

Sections, matching [TEMPLATE.md](../../design/proposals/TEMPLATE.md). A small change uses Metadata (`Status`, `Authors`, `Implementation`), `Summary`, `Motivation`, `Detailed design`, `Components touched`, and `Alternatives considered`.

1. **Metadata**: `Status` (Proposed, Approved, Implemented, Rejected, or Withdrawn; date; commit checked; one-line skeptical review verdict), `Authors`, `Implementation` (PR link or "not yet implemented"), plus `Direction` when quoting an owner constraint.
2. **Summary**: 3 bullets (≤ 50 words total): problem, change, decision requested.
3. **Motivation** (or **Problem**): the observable failure or cost, with one minimal repro (≤ 10 lines) or measurement. Further cases get one bullet each, with a pointer to the test or fixture. Non-goals only if a reader would assume them.
4. **Proposed solution & Detailed design**: the rule, stated once, in enough detail that someone who is not the author can implement it without asking (syntax/API `.ms` examples, ownership/error/cancellation/edge-case semantics, lowering/runtime, diagnostics/tooling, and a diagram only where lifetimes/layout/order matter).
5. **Components touched**: a table of components that change, with the test for each.

   | Component | Change | Test |
   | --- | --- | --- |
   | `src/compiler/check` | new rule, diagnostic | conformance reject case |

6. **Alternatives considered**: do nothing, the smallest version, and the real runner-up, one or two lines each with the evidence it lost.
7. **Stages**: one line per stage with its check; each lands green. Omit when there is one stage.
8. **Open questions**: only where the language or user-visible behavior changes, each with a recommendation.

Omit optional sections (`Fit with the language`, `Measured benefit`, `Compatibility`, `Future directions`) by leaving them out when they do not change the decision.

Cut on sight:
- history of how the idea evolved, rejected syntax that nobody proposed, and restated context from other proposals (link instead);
- full programs where an excerpt shows the point, and tables that repeat prose;
- implementation detail the code will show (function-by-function walkthroughs, line-number tours); keep the contract and the invariants;
- stage detail beyond the check that gates it.

Once implemented, cut the proposal to Summary, Status, and the decisions that are not obvious from the code, and move durable lessons to `design/wiki/`.

## Step 3: check the syntax

Every `.ms` example must pass `ms check` against current main before the proposal is committed.

- Build `ms` from main (`make build`), put each example in a scratch project, and run `ms check`.
- For APIs or syntax the proposal adds, check against stubs: write the declaration as a stdlib-style `fn` with a placeholder body so the call sites type-check. Mark only the stubbed lines.
- A rejected example must fail with the quoted diagnostic. Paste real output, not recollection.
- If an example needs syntax that does not check, it is a language change: say so in Summary and Open questions.

## Step 4: simplify, then review

- List every new concept, name, flag, type, keyword, runtime entry point, and pass. For each: can an existing mechanism cover it? Can the first version drop it? Delete what cannot be justified, and record what was removed.
- Prefer one rule over two; prefer a stdlib function over syntax; prefer a smaller first stage.
- Keep Linux, macOS, and Windows at parity; never propose disabling a test on a platform.
- Run the skeptical review in [AGENTS.md](../../AGENTS.md) on the finished file, giving the reviewer the file rather than your conclusion. Apply its changes and record the verdict in one line of Status.
- Last, reread for length: delete every bullet that does not change the decision or the build.
- Run `make repo-check`; keep `match` flat in examples.
