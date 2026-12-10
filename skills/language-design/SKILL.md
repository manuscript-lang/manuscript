---
name: language-design
description: Design or review Manuscript language, standard-library, runtime, compiler, or tooling choices against current decisions and Chinmay's design taste, with acceptance cases.
---

# Language design

Chinmay's words: "no special casing, everything cleanly handled by language rules and semantics"; "one obvious way, consistent naming"; "present design decisions with before/after `.ms` examples showing both alternatives"; "bring me only real forks." Language choices serve fast and safe first, then agents writing correct code: errors are specific and say what to write instead, lints teach the idiom, and the same input always gives the same answer. Ownership is one owner, borrow by default, no hidden copies.

Use for semantic rules or proposals to add/remove syntax and language concepts. Apply the taste rules below and read [language lessons](../../design/wiki/language/index.md).

- Start with a concrete program that is hard to express; try existing functions, types, matching, and scoped cleanup before adding a concept.
- Read the relevant [core language](../../documentation/core-language/_index.md), [modules](../../documentation/core-language/modules/_index.md), and [cleanup](../../documentation/core-language/cleanup/_index.md) chapters, and verify documented rules against current source and tests.
- Specify accepted/rejected source, inferred vs explicit types, arguments, evaluation order, aliasing, errors, and scope exits; separate an accepted direction from verified implementation.
- Preserve explicit nominal relationships/conversions, one function kind, sequential calls, expected failures as `Error` values, and lexical cleanup unless the user changes those choices. Do not revive removed helpers under new names.
- Invocation labels are optional for every declared parameter; bind unlabeled arguments by position, keep deterministic mixed binding, and preserve written evaluation order. Function types are `fn(Int) Int` (parameter names are not identity; defaults are callable permissions, not function-type identity).
- Values have one owner and move at their last use. Borrow is the default: parameters borrow unless `var` (`fn f(var xs &List[Int])`; calls write `f(xs)`) or `move` (when a body keeps a value). An owned value may go where a borrow is expected, never the reverse; `.clone()` is the only copy (no refcounts, no hidden copies). See [ownership rules](../../documentation/contributing/ownership-rules.md) and [references](../../documentation/core-language/types/references.md).
- A signature states how each parameter is treated, and bodies are checked against it ([decision](../../design/wiki/language/a-signature-states-how-each-parameter-is-treated.md)). A result that is part of an argument writes `hold` before that argument (`fn hold` on a receiver) and `&` before the result type (`&List[U]` with no space; bounds keep spaces `Hashable & Clonable`). A function is not an owned value, so function types/parameters take no `&`, `move`, or `hold`. A field with `&` (`items &List[String]`) creates a look `type` tied to its source; look `type`s with `fn var next() &T?` iterate without a `Cursor` type. `Map.keys`/`values` and `List.slice` borrow, while `String.slice`/`Bytes.slice` currently copy (`String.view`/`Bytes.view` borrow; Stage 3 aligns `slice`/`view`). Keep `Clonable` only where building a new owned value; interface values arise through checked conversion at typed bindings/arguments, never `Iface(value)` constructors.
- Keep equality/hashing separate from sharing and cleanup (`Equal` and `Hashable` are ordinary source interfaces met by own `equals` and `hash`). Check [stdlib design](../../design/wiki/stdlib-design/one-spelling-per-operation-consolidate-by-domain.md) and [runtime](../../design/wiki/runtime/index.md) before restoring older derived-bound requirements.
- Module-level `NAME := <constant expression>` has no init order; list and map constants of literals are static data and an owner takes a copy ([lesson](../../design/wiki/language/module-level-constants-are-use-site-evaluations-not-stored-v.md)).
- The surface is deliberately not Python (`fn` for functions and closures, `fn(Int) Int` types, `else if`, `true`/`false`, `null`, `void`, `if c { a } else { b }`, `"..."` plain text, `f"..."` interpolating, `r"..."` raw, `import A from "p"`, match arms without `case`; [decision](../../design/wiki/language/surface-syntax-is-its-own-not-python-s.md)). Foreign words (`def`, `lambda`, `elif`, `except`, `class`, `none`) get targeted diagnostics. Blocks are braced (`{ ... }`), single-expression bodies use `=>`, types follow names with no colons (`fn f(x Int) Int`, `n Int := 3`, `[T Comparable]`), and indentation carries no meaning ([decision](../../design/wiki/language/every-block-is-braced-and-arrows-hold-one-expression.md)).
- Trace adopted rules through the [compiler](../../design/wiki/compiler/compiler-change-checklist.md), [tooling](../../design/wiki/tooling-and-docs/tooling-change-checklist.md), and [runtime](../../design/wiki/runtime/runtime-and-stdlib-change-checklist.md) checklists plus [documentation](../documentation/SKILL.md). Implemented rules need acceptance/rejection, diagnostic, and observable native cases.

## Taste

Chinmay's design preferences for Manuscript:

- Optimize for AI writing code and humans understanding it: readable source, visible dependencies, clear boundaries, explainable execution flows, and low token cost.
- Prefer a few consistent, composable concepts; earn every addition over existing functions, types, matching, and scoped cleanup, and fix inconsistent names, mutators, or error policies before adding features.
- Use familiar names and syntax: `fn`, `type`, `enum`, `String`, `import A, B from "p"`, positional calls with optional labels (preserving written evaluation order), and one obvious spelling (`xs[i]` over `List.get`, with diagnostics naming replacements in [removed spellings](../../documentation/core-language/removed-spellings.md)).
- Optional arguments come last in `type` fields, functions, and methods: order required values first, then optional settings (`HttpResponse(status, body, headers)`).
- Make public contracts explicit and infer local details; require exact-signature matching for interfaces and reject compile-time ambiguities (unhashable keys, empty `[]`/`{}` with no inferred type) rather than guessing or falling back slowly.
- Keep intrinsics, compiler bounds, and ambient names small (`Result`, `Error`, `List`, `Map`, `Set`, `ListEntry`, `MapEntry`, and `T?` nullables—`Nullable[T]` is rejected; reject redundant prelude imports or shadowing declarations).
- Keep one function kind (ordinary functions may block); concurrency lives in promises and pipes only ([runtime checklist](../../design/wiki/runtime/runtime-and-stdlib-change-checklist.md)).
- Keep expected failures as values (`T!` always fails with the one `Error`: no custom error types and no `Result[...]` spelling; tell failures apart by `kind`, and return a plain enum when every outcome is expected; preserve results rather than silently flattening). Faults and cancels use plain returns, not C++/DWARF unwinding.
- Never show `match` to unwrap a `Result` in examples/docs: use `?`, `get_or`, or `is_ok`/`is_error`/`err`. Narrow optionals with `v != null` (not `if v := x`), compose chains with method calls, keep `match` flat, and keep examples concise.
- Prefer methods over free functions (free functions only when no single receiver fits, composable with `|`). Keep stdlib functions with >3 parameters as an options `type`, three or fewer positional, and expose host services as module functions rather than ambient authority/getter handles.
- Keep one-owner value memory (`var` for mutation, `.clone()` via `Clonable` for deep copies, `Closeable` scope-end cleanup, no cloning native resource handles), and keep closures strictly borrowing or compile-time erroring (never hidden-copying).
- Keep lowering straightforward (`mir`, in-process LLVM for Release, Cranelift `emit_cl` for Debug, child `lld`, small C runtime) and target parity with checked C; validate perf gains by measurement before adding complexity.
- Keep docs terse, single-home, Manuscript-only (no Node/JS/Go/Python/Rust comparison tables), and document every stdlib `type` with a class comment and example; keep `ms fmt` zero-config and keywords contextual where unambiguous (`continue` as a field).
- Present design decisions with before/after `.ms` code examples showing both alternatives.

## Writing a proposal

Start from [TEMPLATE.md](../../design/proposals/TEMPLATE.md) ([when one is required](../../design/proposals/README.md)); ship it in its implementing PR as `design/proposals/<kebab-name>.md`, never alone. Aim for 80 to 150 lines and no new syntax, type or keyword by default.

- Learn first: `extensions/agent-skill/SKILL.md`, the `documentation/core-language/` pages, the nearest `src/stdlib/*.ms` (`ms search`), and earlier proposals for decisions and rejected ideas, not syntax. Quote any user decision you rely on; a reversal goes in Open questions.
- Sections: Metadata (Status with date, commit and review verdict), Summary (about 50 words), Motivation (one repro or measurement), Detailed design (the rule once, precisely), Components touched (table with a test each), Alternatives considered (do nothing, smallest version, runner-up, with evidence), then Stages and Open questions only when needed. Label claims measured, verified (`file:line`) or hypothesis. Cut history, restated context, walkthroughs the code will show.
- Every `.ms` example passes `ms check` on current main (stub added APIs and mark them); a rejected example shows the real diagnostic.
- List each new concept, name, flag and pass and delete what an existing mechanism covers. Have the independent skeptical reviewer in [AGENTS.md](../../AGENTS.md) read the file, record its verdict, then run `make repo-check`.
