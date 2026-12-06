# Cleanup: wiki, AGENTS.md, and language consistency

* Status: **Approved** (2026-11-29; owner: "all of these make sense" — all recommendations accepted; commit checked: current worktree `wiki_agents_cleanup_proposal`, git metadata outside sandbox; skeptical review: build with changes — applied)
* Authors: Chinmay / agent audit
* Implementation: not yet implemented (Stages 1–2 are proposal-exempt cleanup/bug-fix PRs per `design/proposals/README.md:12`; approved Stage 3 changes ship in focused implementing PRs, never as a proposal-only PR)

## Summary

- **Problem:** Partial migrations (`Optional`→`null`, `hold`/`&T`, braced syntax) and mechanical Rust-to-C rewrites left `design/wiki/`, `AGENTS.md`/skills, docs, diagnostics, and parts of the compiler/stdlib contradicting each other.
- **Change:** Prune and re-ground `design/wiki/`, deduplicate `AGENTS.md`/skills/contributor docs, fix unambiguous compiler/stdlib/diagnostic bugs, and decide 11 open inconsistencies.
- **Decision requested:** Approve Stages 1–2 (cleanup and unambiguous bug fixes) and decide Open questions 1–11 for Stage 3.

## Motivation

- **Wiki bloat and rot (measured):** `design/wiki/` holds 388 `.md` files; `llvm-langref/` alone is 20 files / 27,451 lines / 1.28 MB (62% of non-language wiki bytes), polluting `design/wiki/index.yml` (`src/compiler/emit/**`) and `tools/example-check.mn`. `benchmarks-and-performance/` has 100 files (99 pages; 45 lack `Apply when:`, 39 lack line-start status markers), mostly single-PR logs and deleted Rust-allocator notes. Across the non-`llvm-langref` wiki, 33 unique backticked repo paths do not exist (`toolchain/lld.lock`, `tools/package.mn`, `tests/workflows/cicd.test.cjs`, `src/stdlib/string.mn`, 18 `bench/perf/*` paths).
- **Contradictions in `AGENTS.md`, `skills/`, and contributor docs (verified):**
  - `AGENTS.md:55` and `skills/repository-maintenance/SKILL.md:19` claim PR CI runs `dist-smoke` and path-filters example tests; `.github/workflows/ci.yml:62-78` skips `dist-smoke` on PRs, runs `docs-check` unconditionally, and runs `count-check` on every PR.
  - `skills/create-pr/SKILL.md:32` and `design/wiki/repository/pr-checks-skip-windows-so-dispatch-the-full-matrix.md:5,9` reference nonexistent `cicd.yml` and input `os`; `.github/workflows/ci.yml:16-22` uses `platforms: [all, linux]` while `:8-9` vs `:49` disagree on branch manual runs.
  - `skills/language-design/SKILL.md` contradicts itself and the repo on `interpolating "..."` (`:19`, superseded by `f"..."`), `` `slice` always returns a borrow `` (`:16`, false for `String`/`Bytes`), inline suites (`:14`), `Optional` in prelude (`:32`), and uses `"record"` 5 times despite `:48` banning it.
  - `AGENTS.md:7-12` requires 457 lines across 7 core files at cold start (plus domain checklists/skills) while duplicating `design/wiki/repository/standing-project-rules-from-the-owner.md` (which still cites `mio`, `Rust std static`, and superseded borrow-without-marker links).
- **Language, compiler, and stdlib inconsistencies (verified):**
  - Receiver modifier order flips between methods (`fn var Type.m`, `src/compiler/syntax/parse_decl.c:70-86`) and interfaces (`var fn m`, `src/compiler/syntax/parse_decl_item.c:280-285`).
  - `place[key]?` parses as `MS_E_PROBE` (`src/compiler/syntax/parse_primary.c:144-150`) even outside `if var` heads, breaking `xs[0]?` on `List[Int!]`/`List[Int?]`.
  - `List.get_or` (`src/stdlib/collections/collections.mn:15-18`) and `Bytes.get_or` (`src/stdlib/bytes.mn:64-65`) mutate immutable `:=` bindings, hidden because `src/compiler/check/check.c:76` skips `ms_check_mutation` on stdlib.
  - 15+ compiler diagnostics advise removed `Optional` methods (`get_or`, `get_or_else`, `is_some`, `map`), colon syntax, or `var fn` on methods (`src/compiler/syntax/parse_primary.c:159`, `src/compiler/syntax/diag_codes.c:108`, `src/compiler/check/members.c:137-143,153`, `src/compiler/check/mismatch.c:106`, `src/compiler/check/bodies.c:390`).

## Detailed design

### 1. Wiki (`design/wiki/`)

- **Relocate `llvm-langref/`:** Move `design/wiki/llvm-langref/` (20 files, 1.28 MB) to `design/references/llvm-langref/` (or delete), unlink from `design/wiki/index.md` and `design/wiki/index.yml`, and link once from `src/compiler/emit/README.md` (fixing `toolchain/lld.lock` to `cmake/toolchain/lld.lock`).
- **Fix `design/wiki/index.yml`:** Replace dead `"toolchain/**"` (`:52`) with `"cmake/**"`; add `"src/base/**"`, `"src/compiler/emit_cl/**"`, `"src/compiler/project/**"`, `"src/compiler/natives/**"`, `"src/runtime/io/**"`, `"src/runtime/sys/**"`, `"src/runtime/entry/**"`, `"src/lint/**"`, `"design/proposals/**"`; drop redundant `"bench/perf/**"`, `"bench/agent/**"`, `"tools/repo-check.mn"`.
- **Shrink `benchmarks-and-performance/` (99 to ~18 pages):** Keep durable methodology/policy pages; delete ~65 single-PR changelog notes and Rust-allocator/`Vec`/`ed25519-dalek` pages; replace the 122-line `deleted-perf-investigations-and-where-to-find-them.md` graveyard with a 1-line git-hash note in `bench/perf/README.md`; merge the 5 `split` pages, 4 `fs` inline-scheduling pages, 4 string-fusion pages, and 5 list-fusion pages; move compiler/runtime invariants (such as `large-programs-compile-as-parallel-llvm-modules.md`) to `compiler/` or `runtime/`.
- **Delete or rewrite active contradictions across domains:**
  - `language/` (66 to ~39 pages): delete superseded pages (`results-borrow-parts-of-their-arguments-without-a-marker.md`, `optional-values-need-presence-and-extraction-methods.md`, `optional-and-result-get-borrow-and-print-as-source-cases.md`, `result-types-use-python-aligned-surface.md`, `keep-short-bodies-available-without-a-second-function-kind.md`, `error-translation-does-not-need-a-dedicated-standard-helper.md`); keep and update `mutable-data-uses-explicit-copying.md` (retaining its active decision against `with_*` replacement APIs while fixing `"record"` wording and links); update `surface-syntax-is-its-own-not-python-s.md` (`f"..."` is valid), `a-signature-states-how-each-parameter-is-treated.md` (Stage 2a landed; `SortedMap.keys`/`values` in `src/stdlib/collections/sorted.mn:326,343` return `List[SortedItem[T]]`), `print-is-the-one-prelude-function.md` (`ok_or` is also prelude), `string-view-is-an-explicit-borrow-slice-stays-a-copy.md` / `string-positions-are-byte-offsets.md` (`String.slice` clamps), `immutable-bindings-are-colon-assign-and-let-is-removed.md` (no `if v := opt`; fix garbled Verify), and scrub `def`/`->`/`let`/`none`/`True`/`impl`/`var fn`.
  - `compiler/`: delete `compile-time-is-spent-in-llvm-and-serial-mir-passes.md` (contradicts `src/compiler/emit_cl/` Cranelift Debug backend and parallel MIR opt) and pure-Rust `impl` pages (`structural-property-bits-...`, `generic-instances-resolve-...`); trim 4 mega-pages (`moves-and-closes-...`, `lowering-borrows-...`, `debug-frames-...`, `compiler-passes-...`), removing deleted `var fn close`, `Shared`, `cleanup.push`, `Optional` methods, and `StringBuilder`.
  - `runtime/`: delete `newer-stdlib-direction-needs-checkout-reconciliation.md` (claims Optional methods exist), `typed-json-is-generated-per-type-like-format-and-equality.md` (superseded by shape tables), and Rust-only `a-tcp-read-copies-out-of-a-scratch-buffer-...`; merge 3 HTTP connection-stealing pages to 1, 2 promise-scheduler mega-pages to 1, 2 unwind/cancel pages to 1, and cross-domain duplicates with `stdlib-design/`; fix `scheduler-stress-mode-...` (`MS_SCHED_STRESS` is compiled into `src/runtime/entry/start.c:250`), `concurrency-is-promises-and-pipes-only.md` (`for x in stream`), `a-deferred-read-...` (no `ReadStream.read()`), `main-exit-skips-plain-frees-...` (`make leak-check` exists), and `runtime/index.md` (no task hibernation, no sleep-count tripwire); reconcile `an-inline-blocking-call-starves-posts-from-other-threads.md` with `src/runtime/std/fs_job.c:47` (Open question 9).
  - `stdlib-design/`, `testing-and-conformance/`, `tooling-and-docs/`, `repository/`: fix `to_string()` vs `format()` (`one-spelling-per-operation-consolidate-by-domain.md:7-9`), delete `request_bytes`/`Channel`/`Scanner`/`*Args` relics, fix false PR-CI gate claims (`close-matrix`, `resource-matrix`, `scaling-check`), fix `fuzz-regressions-...` (`tools/conform.mn` has `fuzz-gen`/`fuzz`), fix `tools/conform.mn` vs `tools/conform-run.mn`, fix `diagnostics-are-cause-fix-and-tools-key-on-the-cause.md:35` (`x => x * 2`), fix `a-checkout-copy-of-a-bundled-file-is-the-bundled-module.md:21-22` and `readable-formatting-needs-paragraphs-while-retaining-inline.md:17-19` self-contradictions, and rewrite `repository/` for `ci.yml`, libuv/Windows (no `mio`), C runtime (no `Rust std`), and `cmake/toolchain/`.
- **Scrub checklists and add guards:** Cut `runtime-and-stdlib-change-checklist.md` (147 to ~40 lines); update `compiler-change-checklist.md` (add `emit_cl`/`natives`, drop `impl` and empty `expect-fail.txt`) and `tooling-change-checklist.md` (fix `src/stdlib`, `target/debug/ms`, braced-`if` rule). Add checks in `tools/repo-check.mn` so every `index.yml` glob matches, every domain `index.md` matches its directory, and no relative link in `design/wiki/` or `skills/` breaks.

### 2. `AGENTS.md`, `skills/`, `VISION.md`, and contributor docs

- **Single source of truth & leaner startup:** Remove the 16-rule duplicate summary in `AGENTS.md:44-57` (keep repo-wide invariants once, linking `standing-project-rules-from-the-owner.md` and workflow skills), remove duplicate `## Standing rules` in `skills/bug-bash/SKILL.md:26-28` and `skills/perf-bash/SKILL.md:30-32`, and load `VISION.md`, `architecture.md`, and `development.md` on demand by task.
- **Fix factual errors in `AGENTS.md`:** Align `:38` with `src/layers.txt` (add `compiler/natives`, `compiler/emit_cl`; note `lint` enforces `src/layers.txt`), deduplicate `"ask before any dependency"` (`:44`), fix `:55` PR CI steps (runs `ctest`, `lint`, `repo-check`, unconditional `docs-check`, `conform`, `count-check`; not `dist-smoke`; drop false claim that `pull-request-ci-has-a-ten-minute-budget.md` predates C), fix `:63` `make verify-full` (`conform`, `removed-check`, `book-check`, `dist-check`), and reconcile `:56` ("fewer, larger PRs") with `standing-project-rules-from-the-owner.md:9` ("stack PRs") and `skills/create-pr/SKILL.md:21` ("one problem per PR").
- **Fix `skills/` inconsistencies:** In `skills/language-design/SKILL.md`, fix `interpolating "..."` → `f"..."` (`:19`), `slice always returns a borrow` (`:16`), stale inline suites (`:14`), `Optional[T]` rejection (`:32`), `emit_cl` Debug backend (`:42`), replace `"record"` with `"type"` (`:16,29,38,52` matching `:48`), and deduplicate repeated bullets. Fix `skills/author-proposal/SKILL.md:8` (never proposal-only PR) and `:28-47` vs `design/proposals/TEMPLATE.md` (`TEMPLATE.md:10` broken `other-proposal.md`). Fix `skills/create-pr/SKILL.md:32` (`ci.yml`, pending Open question 10; deduplicate `:30`/`:34`), `skills/perf-bash/SKILL.md:10` (`bench/perf/results.md` + `groups.txt`), `skills/simplify/SKILL.md:41-43` (duplicate link), `skills/repository-maintenance/SKILL.md:19-22`, and `skills/README.md` (list all 13 skills).
- **Fix `VISION.md` and `documentation/contributing/*`:** In `VISION.md`, fix `"Braced blocks"` and `"nominal types"` (`:31`), `mn check --only lint` / `mn map --view inspect` (`:36`), and note Cranelift Debug (`:34`). Rewrite `documentation/contributing/ownership-rules.md` to declared `move`/`hold`/`&T` C rules (removing `f(var xs)` at `:75`, false "no indexed assignment" at `:84`, `var fn`, `.copy()`, `StringBuilder`, Rust structs). Fix `documentation/contributing/development.md` (`make fmt`, `display_helper_decoding_matches_the_layouts`, `tools/conform.mn -- lint` and `cmake/Conform.cmake:67`, duplicate `count-check`, Rust `target/stress`/`ms-rt` and `tools/stress-sched.mn:10-12`, `tests/snippets/`, PR CI / nightly lists), `architecture.md`, `runtime-conventions.md`, `compiler/*`, `src/README.md`, and `src/OWNERS`.

### 3. Language, compiler, stdlib, and canonical docs

**3a. Unambiguous bugs, stale diagnostics, and doc drift (no language change):**
- Enable `ms_check_mutation` on stdlib modules (`src/compiler/check/check.c:76`), fix `List.get_or` (`src/stdlib/collections/collections.mn:15-18`) and `Bytes.get_or` (`src/stdlib/bytes.mn:64-65`) to use `var position = index`, and mark `List.get_or`'s `default` parameter `hold`.
- Fix `copy_type()` (`src/compiler/syntax/parse_bind.c:446-472`) to preserve `is_ref`, `holding`, and `implied_default`.
- Add `UInt64` to `Numeric` (`src/stdlib/collections/collections.mn:1177`), drop spurious `Clonable` bounds from `List.slice` (`collections.mn:217`, fix `:248`) and `Map.values` (`collections.mn:831`), and scrub 7 literal `none` comments plus ~73 mechanical `none`→`null` wording artifacts and stale colon examples across `src/stdlib/`.
- Update 15+ stale diagnostics (`src/compiler/syntax/parse_primary.c:159`, `parse_core.c:437`, `parse_decl_item.c:109,113,126,360`, `parse_expr.c:520`, `diag_codes.c:108`, `token.h:8`; `src/compiler/check/mismatch.c:106`, `members.c:137-143,153`, `nullable_methods.c:118-137,160`, `resolve.c:179-185`, `exprs_ops.c:390`, `signatures.c:140`, `implements.c:193`, `bodies.c:390`) to stop advising removed `Optional` methods, colon syntax, `var fn` methods, or `#comment`.
- Re-sync `documentation/core-language/` (`grammar.md`, `removed-spellings.md`, `optionals.md`, `collections.md`, `text-and-bytes.md`, `references.md`, `pattern-matching.md`, `results.md`, `contracts.md`, `declarations.md`, `named-types.md`) and `extensions/agent-skill/` (`references/validation.md:26,48,58`, `SKILL.md:101`).

**3b. Language and stdlib consistency changes (gated on Open questions 1–8; `ms` is not built in this worktree, so `mn check` runs in the implementing PR):**

```manuscript
// Today: flipped modifier order in interfaces, and `xs[0]?` fails to parse as try
interface Counter {
    var fn bump() Void
}
type Tally { count Int }
fn var Tally.bump() Void { self.count += 1 }

// Proposed: one modifier order (`fn var`), and `?` unwraps indexed elements
interface Counter {
    fn var bump() Void // proposed
}
fn first_err(xs List[Int!]) Int! {
    return xs[0]? // proposed: MS_U_TRY outside `if var` heads
}
```

- **Unify modifier order & `?`:** Support `fn var`/`fn move`/`fn hold` in `interface` declarations (`src/compiler/syntax/parse_decl_item.c`) with a mechanical fix from `var fn`/`move fn`/`hold fn`; scope `MS_E_PROBE` strictly to `if var` heads (`parse_primary.c:144-150`, or remove it entirely) so `xs[0]?` parses as `MS_U_TRY`.
- **Finish `Optional`→`null` & remove syntax leftovers:** Print absent `T?` as `"null"` and present as bare value (`src/runtime/std/shape_text.c:148-157`), rename `expect_some`/`expect_none` (`src/stdlib/test/test.mn:141-150`), scrub `"some"`/`"none"` panics (`core.mn:318`, `iotest.mn:175`), and remove 4-space `var ( ... )` groups (`parse_bind.c:284-381`) and `var _ =` (`parse_bind.c:90`).
- **Unify stdlib contracts:** Align `slice`/`view` across `String`, `Bytes`, and `List`; align `get()` (`&T?`, non-faulting) and `get_or()` (required `fallback`); borrow keys in `Map.remove`/`Set.remove` (`collections.mn:748,1039`); reconcile `T?`-last on `fn` params (`bodies.c:489-494`); rename `FileHandle.clone()`→`duplicate()` (`os/fs.mn:248`); audit non-`var` mutating I/O methods; drop duplicate `String.as_bytes()`; add `clear()` to `List`/`Queue`/`PriorityQueue`; align `String.reverse()`/`Bytes.reversed()`; complete sized-integer conversions (`src/stdlib/core/intrinsics.mn:238-323`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `design/wiki/` & `design/references/` | Move `llvm-langref/`, fix `index.yml`, prune/rewrite stale pages | `make repo-check`, `make docs-check` |
| `AGENTS.md`, `skills/`, `VISION.md`, `documentation/contributing/` | Deduplicate, fix CI/layer/rule drift, rewrite `ownership-rules.md` | `make docs-check`, `make book-check` |
| `documentation/core-language/`, `extensions/agent-skill/` | Sync syntax, `null`, `hold`/`&T`, collection/Optional rules | `make docs-check`, `make book-check` |
| `src/compiler/{syntax,check,own}` | Enable stdlib mutation check, fix `copy_type`, update diagnostics, Stage 3 rules | `ctest --preset ci`, `lint`, `make conform` |
| `src/runtime/std/`, `src/stdlib/` | Fix hidden bugs, `Numeric`, `Clonable`, comments, Stage 3 uniform APIs | `make conform`, `make count-check`, `make verify-full` |
| `tools/repo-check.mn`, `.github/workflows/ci.yml` | Add wiki link/glob/index checks, align branch dispatch/`merge_group` | `make repo-check` |

## Compatibility

- `var fn`→`fn var` in interfaces: 75 hits across 33 files (`src/stdlib/`, `tests/`); ship `--fix` diagnostic and `tests/checks/removed/` entries.
- `Optional` formatting & `expect_some`/`expect_none`: 279 helper hits across 25 files, `"some("` in 48 test files, `"none"`/`"got none"` in 31 test files; add `tests/checks/removed/` entries.
- Scoping `MS_E_PROBE` to `if var` heads: non-breaking (0 migrations); full removal of `MS_E_PROBE` reverses `design/proposals/question-mark-unwraps-optionals.md:27` and touches `src/stdlib/os/tree.mn:163,176,418` + 5 test files.
- `var (` groups: 8 test files; `var _ =`: 0 hits. `Map.remove`/`Set.remove` borrowing keys: non-breaking.

## Alternatives considered

- **Do nothing:** Agents keep following stale rules (`cicd.yml`, `if v := opt`, removed `Optional` methods) and hitting hidden stdlib/compiler bugs.
- **Wiki/docs cleanup only:** Resolves doc drift in Stage 1, but forces docs to enshrine broken `xs[0]?`, flipped `var fn`/`fn var`, and 3-way `slice`/`get` splits.
- **Three separate proposals:** Splits coupled contradictions (`slice`, `Optional` formatting, `var fn` span wiki, skills, docs, diagnostics, and stdlib); this umbrella proposal collects all decisions once while Stages 1–3 land as separate PRs.

## Stages

1. **Stage 1 — Wiki, `AGENTS.md`, skills, and contributor docs (proposal-exempt PR):** Prune/rewrite `design/wiki/`, move `llvm-langref/`, deduplicate `AGENTS.md`/`skills/`, fix `VISION.md`/`documentation/contributing/`, add wiki checks to `tools/repo-check.mn`. Gate: `make repo-check`, `make docs-check`, `make book-check`.
2. **Stage 2 — Stale diagnostics, core docs, and unambiguous bugs (proposal-exempt PR):** Fix stdlib mutation check + `List.get_or`/`Bytes.get_or`/`copy_type`/`Numeric`/`Clonable`, diagnostics, `documentation/core-language/`, and `extensions/agent-skill/`. Gate: `ctest --preset ci`, `cmake --build --preset ci --target lint`, `make conform`, `make verify`.
3. **Stage 3 — Approved language/stdlib changes (focused implementing PRs):** Land owner-approved items from Open questions 1–11 with mechanical fixes. Gate: `make verify-full`, `make count-check`, plus macOS/Windows `ci.yml` dispatch where runtime behavior changes.

## Open questions

1. **Interface modifier order:** Unify to `fn var`/`fn move`/`fn hold` matching methods (recommended), or keep `var fn` in interfaces?
2. **`Optional` formatting & test helpers:** Format `null` / bare value in `src/runtime/std/shape_text.c:148-157` and rename `expect_some`/`expect_none`→`expect_present`/`expect_null` (recommended), or document `"none"`/`"some(v)"` in `documentation/core-language/basics/text-and-bytes.md:257`?
3. **`place[key]?` (`MS_E_PROBE`):** Scope `MS_E_PROBE` strictly to `if var` heads so `xs[0]?` unwraps everywhere else with zero breaking change (recommended, preserves `design/proposals/question-mark-unwraps-optionals.md:27`), or reverse that decision and remove `MS_E_PROBE` entirely (using `if var x = m.get(k)`)?
4. **`slice` vs `view`:** Honor `design/proposals/string-view.md:11,17` (~400 call sites) by making `List.slice` copy and adding `List.view` while aligning bounds/error behavior (recommended), or reverse `string-view.md` so `slice` always borrows `&T` and retire `view`?
5. **`get()` and `get_or()`:** Standardize `get()` to borrowed `&T?` (drop faulting `Bytes.get`) and `get_or()` to required `fallback` (recommended), or keep per-type variants?
6. **`Map.remove` / `Set.remove`:** Borrow lookup keys to match `SortedMap`/`SortedSet` (recommended), or keep `move`?
7. **`T?` params last:** Enforce `T?`-last on `fn` params with an explicit exception for `ok_or` (recommended, matches `skills/language-design/SKILL.md:30`), or formally scope `T?`-last to `type` fields (`src/compiler/check/bodies.c:489-494`) and drop implicit `= null` on non-trailing `T?` params?
8. **Syntax leftovers:** Remove 4-space `var ( ... )` groups and `var _ =` (recommended), or keep them?
9. **`ms_fs_run` (`src/runtime/std/fs_job.c:47`):** Resolved (keep `ms_task_others_stalled()` in C and document in `design/wiki/runtime/an-inline-blocking-call-starves-posts-from-other-threads.md` not to widen `others_stalled` to joining tasks).
10. **CI branch dispatch, `merge_group`, & Dependabot:** Resolved (align `.github/workflows/ci.yml:8-9` comments with `:49` allowing `platforms: all` on manual branch dispatch; remove `merge_group` from `tools/repo-check.mn` and `ci.yml`; update `documentation/contributing/maintenance.md:21` to match "no merge queue / close Dependabot PRs").
11. **Terminology (`type` vs `"record"`):** Enforce `type` everywhere (recommended), or allow `"record"` in prose for struct-like `type` declarations?
