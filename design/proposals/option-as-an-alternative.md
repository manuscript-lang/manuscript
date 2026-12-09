# Option as an ordinary alternative type

* Status: **Proposed** (2026-12-09, checked against `829731ff`; an independent reviewer found no correctness bug, and its findings on dead code, the tag-fold condition and test coverage are fixed in this PR)
* Authors: [Chinmay](https://github.com/chinmaymk)
* Implementation: implemented in this PR
* Direction: no user-visible change; delete the six `opt.*` ops rather than add layers (Chinmay).

## Summary

- Problem: `T?` had its own MIR type kind (`MK_OPT`, removed in the first commit of this PR) and six ops (`opt.some`, `opt.view`, `opt.none`, `opt.is_some`, `opt.get`, `opt.unbox`), its own verifier rules, its own emitter code in LLVM and Cranelift, and its own drop and clone glue. An alt already does the same job.
- Change: `T?` is an alt (`MirTyData.std == MSTD_OPTION`, cases `none`, `some(value)`). The general alt layout gets the niche and a byte tag; the six ops and `drop_opt`/`clone_opt` go.

## Motivation

- Every pass that handled alts handled options a second time (simplify, copyelim, range-prove, verifier, glue, both emitters). Verified: `git diff 829731ff --stat` shows the matching deletions.
- A user alt with two cases (`Found(Int) | Missing`) paid for a word tag; an option already used a byte.

## Detailed design

- Type: `mir_ty_opt(elem)` (`mir_module.c`) interns an alt named `opt<elem>` with `std = MSTD_OPTION`, so `MirTy` equality and `ms build --emit mir` stay stable; `mir_print` hides it, printing `elem?`.
- Layout (`mir_layout.c`, `alt_shape`): an option is one of three niches or inline.
  - `MIR_NICHE_WORD`: nullable pointer payload, one word, `0` is none.
  - `MIR_NICHE_STR`: a string, two words, the none word is `NONE_STRING_WORD`.
  - `MIR_NICHE_CELL`: boxed recursive option, one pointer to a tagless block, null is none.
  - Otherwise inline: byte tag, then payload leaves in declared order.
- General alts: two-case inline alts get a byte tag when a leaf shares its word (or when the alt is an option). When no leaf can share it (first payload leaf is a word), the tag stays a word: a byte tag there leaves seven padding bytes that every copy moves.
- Ops: `alt.new/tag/get/view/release/take` carry the niche logic once per backend (`emit_alt_op`, `clx_alt_op`). `mir_b_opt_*` builders wrap them so lowering reads as before.
- Ownership: a unit-case `alt.new` (no fields) is borrow-mode and vacuous, so `none` needs no drop; `alt.view` of a lent payload is never dropped (the old `opt.view`).
- Glue: `drop_alt`/`clone_alt` handle options; boxed options go through the same chain-tail loop as other boxed alts.
- Runtime: options keep `MS_SHAPE_OPTIONAL`; alts with a byte tag set `MS_SHAPE_BYTE_TAG` (existing flag, `src/abi/shape.h`), derived from the first leaf.

## Components touched

- `mir/` (types, layout, ops.def, builder, verify, analysis, elab, expand, glue, data), `lower/`, `opt/` (simplify, copyelim, range-prove), `emit/`, `emit_cl/`, one unit test, one command fixture and `tests/lang/alternatives/two-case-tags-byte-and-word.ms`.

## Ownership rules

- A case with no fields builds nothing owned: `alt.new` with `nargs == 0` is a borrow-mode, vacuous result for every alt (`mir_analysis.c`, `mir_verify.c`). Boxed unit cases point at static `ms.unit.*` blocks, and niche none is a null or sentinel word, so nothing needs a drop.
- `alt.tag` of a constructor folds to the case constant whatever the payload holds. `alt.get` of an owner folds only when the payload needs no drop (`sm_known_alts`); `alt.view` always folds.

## Risks

- Every unboxed two-case alt changes layout, not only options: its tag is a byte when a payload leaf can share the word. Runtime readers go through `MirShape` and `MS_SHAPE_BYTE_TAG` (`json`, `eq`, `hash`, clone). `tests/lang/alternatives/two-case-tags-byte-and-word.ms` covers a byte-tagged and a word-tagged alt through list and clone; conform covers the rest.
- A boxed option's `none` still gets a static unit symbol it never reads (`mird_unit_sym`); skipping it is a follow-up.
- Niche knowledge is derived in `alt_niche`; `mir_glue.c` and `mir_data*.c` still ask `mir_opt_is_nullable` and `mir_opt_has_flag`. Fold them into `shape->niche` when next touched.

## Alternatives considered

- Keep `MK_OPT` and only share emitter helpers: leaves the six ops and the double handling; rejected as the smaller deletion.
- Always use a byte tag for two-case alts: measured `guard-resultvar` +10.5% instructions (34.85M to 38.51M) because LLVM copied the seven padding bytes of `Int!`. Rejected for the rule above.
- Byte tag only for options: keeps user alts at a word. Rejected: `Flag(Bool) | Count(Int8)` shrinks from 16 bytes to 2.

## Testing

- `conform` (5937 fixtures), `conform-release`, `count-check`, `ctest --preset ci` (83), lint, `repo-check`.
- `perf-counts` against a base build: all within 0.03% except two `guard-http-request*` entries that vary about 1% between identical runs.
- Cranelift Debug builds run by conform's default; LLVM Release by `conform-release`.
