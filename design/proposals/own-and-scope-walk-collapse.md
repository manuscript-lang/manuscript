# Delete `scope_walk` and simplify `compiler/own` passes

* Status: **Approved** (2026-12-13, checked against `702f9da6`; revised after skeptical review: kept `ms_own_changes` and `ms_own_unused` in `compiler/own` using `ms_facts_ref` to preserve `modcache` soundness and `TIER_*` gating, replaced `lsp_completion.c`'s `scope_walk` call with a local AST scope finder to avoid checker early-return misses and `tooling/` plumbing, kept `look_stores.c`'s `OwnScopes` lifetime checks intact, and preserved `uses.c` Pass 2 when `ms_own_escapes` marks escaping method values)
* Authors: Antigravity
* Implementation: single PR (`compiler-pr5-own-collapse`)

## Summary

- Problem: After PR #8909 folded five checker walks into `check/bodies.c`, `check/scope_walk.{c,h}` (310 LOC of lexical scope walker) survives only for `own/changes.c`, `own/look_stores.c:ms_own_unused`, and `lsp/lsp_completion.c`, even though `MsFacts.refs` already resolves every name and assignment target to its declaration node. In `compiler/own/`, `uses.c` runs three module walks with a `SkipNodes` cache (`ms_own_uses_infer` + `ms_own_uses_report`) even though Pass 3's three diagnostics depend only on facts already available in Pass 1, and `reads.c` (38 LOC) + `borrows_internal.h` (63 LOC) exist only to split three tiny functions out of `borrows.c`.
- Change:
  1. Delete `ms_scope_walk_module` and `src/compiler/check/scope_walk.h` (rename the remaining unknown-binding/fallthrough helpers in `scope_walk.c` to `body_flow.c` and move `MsVarFix`/`ms_var_fix` to `check/program.h`). Rewrite `own/changes.c` and `own/look_stores.c:ms_own_unused` to use `ms_facts_ref` directly (preserving `TIER_CHANGES`/`TIER_UNUSED` gating and `modcache` soundness) and replace `lsp_completion.c`'s `scope_walk` call with a small local AST scope finder.
  2. Eliminate `uses.c` Pass 3 (`ms_own_uses_report`) and `MsUsesSkips` (`SkipNodes`) by reporting its three diagnostics during Pass 1 and having `ms_own_escapes` return whether any escaping method value was marked so Pass 2 only runs when needed.
  3. Inline `own/reads.c` (38 LOC) into `own/borrows.c`, delete `own/reads.c` and `own/borrows_internal.h`, and deduplicate `collect_returns` in `own/result_borrows.c`.
- Decision requested: none (no language, syntax, diagnostic gating, or user-visible semantic change).

## Motivation

`check/scope_walk.{c,h}` is the last vestige of the pre-PR-#8909 multi-walk checker. Maintaining a parallel `MsBindingList` with `MsNameIndex` hashing, shadowing chains, and `MsScopeSite` across every AST construct costs 310 LOC in `check/` solely to serve three callers that either already have resolved `MsFacts.refs` (`own/changes.c`, `own/look_stores.c:ms_own_unused`) or only need `(name, decl_offset)` pairs at one cursor marker (`lsp_completion.c`).

Similarly, `own/uses.c` builds a `MsUsesSkips` node list during Pass 1 only to decide which callables to re-walk in Pass 2 (after `ms_own_escapes`) and Pass 3 (`ms_own_uses_report`). Pass 3's three diagnostics (`moves_out_of_borrowed_result`, `clone` of look records, and `var` interface parameters) depend only on `ms_own_result_is_borrowed` (computed in `ms_own_begin`), `ms_own_look_record`, and `MS_CONV_INTERFACE_VIEW` — none of which change between Pass 1 and Pass 3.

Non-goals: no change to `MsFacts`, `modcache` format, `TIER_*` multi-module diagnostic gating, or `look_stores.c`'s `OwnScopes` lexical-lifetime checks. Every C file remains ≤ 1,000 lines (`ms_lint`).

## Detailed design

### 1. Delete `ms_scope_walk_module` and `scope_walk.h`

- **Split `scope_walk.c`:** Remove lines 1–233 (`ms_scope_walk_module` and `MsBindingList`), delete `scope_walk.h`, rename `scope_walk.c` → `body_flow.c` (270 LOC), and move `MsVarFix` + `ms_var_fix` to `src/compiler/check/program.h`.
- **Rewrite `own/look_stores.c:ms_own_unused` using `ms_facts_ref`:** Walk each module with `ms_walk_decl`. Record candidate locals (`MS_S_BIND`, `MS_S_IF` narrowing, `MS_E_MATCH` payload) in a flat `uint32_t *by_node` map indexed by AST node ID (`facts->node_count + 1`). On `MS_E_NAME` reads, resolve via `ms_facts_ref(facts, expr->id)` (`MS_REF_LOCAL`, `ref->decl.node`); on `MS_S_ASSIGN` plain-name assignments, resolve via `ms_facts_ref(facts, stmt->id)`. Preserves exact `TIER_UNUSED` gating and avoids any `modcache` interaction.
- **Rewrite `own/changes.c` using `ms_facts_ref`:** Walk each module with `ms_walk_decl` (tracking current `MsMethod *`, `MsDecl *impl`, and lambda scope boundary). Index local/param mutability and `MsBindingKind` by declaration node ID (`facts->node_count + 1`), resolving `root` via `ms_facts_ref(facts, root->id)` (`MS_REF_LOCAL`, `MS_REF_PARAM`, `MS_REF_SELF`). Preserves exact `TIER_CHANGES` gating and `MsVarFix` attachments.
- **Local scope finder in `lsp/lsp_completion.c`:** Replace `ms_scope_walk_module` and `MsBindingList` with a compact (~55 LOC) AST walker inside `lsp_completion.c` that collects `(MsName, MsPos)` bindings in scope at `MARKER` and `left->id` for `left.MARKER`. Immune to checker early-returns (e.g., `call_target.c`, invalid index expressions) and adds zero `check/`/`tooling/` plumbing.

### 2. Collapse `uses.c` Pass 3 and `MsUsesSkips`

- Emit `uses.c`'s three diagnostics during Pass 1 (`report = true`) without skipping `set_use`; run Pass 2 with `report = false` so nothing double-reports.
- Change `ms_own_escapes` (`result_borrows.c`) to return `bool` (`true` iff it marked any escaping method value as `MS_USE_MOVE`). Skip Pass 2 completely when `ms_own_escapes` returns `false`.
- Delete `MsUsesSkips`, `SkipNodes`, `note_reportable`, `note_escape_input`, `prep_first_expr`, and `ms_own_uses_report`. Run `ms_own_uses_infer` under `PASS(TIER_USES, ...)` in `own.c`, preserving exact tier ordering and multi-module isolation.

### 3. Inline `reads.c` into `borrows.c` and deduplicate `collect_returns`

- Move the three functions from `own/reads.c` (38 LOC) into `own/borrows.c` (keeping `borrows.c` ≤ 975 LOC), and delete `own/reads.c` and `own/borrows_internal.h` (63 LOC).
- Deduplicate `collect_returns` in `own/result_borrows.c:507–517`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check/{scope_walk.*,body_flow.c,program.h,check_internal.h}` | Delete `ms_scope_walk_module` & `scope_walk.h`; move `MsVarFix` to `program.h` | `conform --phase check`, `lint` |
| `src/compiler/own/{changes.c,look_stores.c}` | Replace `ms_scope_walk_module` with `ms_facts_ref` node lookup | `conform --phase check` |
| `src/lsp/lsp_completion.{c,h}` | Local AST scope finder for completion marker | `ctest -R lsp` |
| `src/compiler/own/{own.c,own_internal.h,uses.c,result_borrows.c,borrows.c,reads.c,borrows_internal.h}` | Drop `uses` Pass 3 & `MsUsesSkips`, inline `reads.c`, delete `borrows_internal.h` | full `conform`, `ctest`, `lint`, `repo-check` |

## Alternatives considered

- **Do nothing:** Keeps 310 LOC of obsolete `scope_walk` machinery, a 3-pass `SkipNodes` cache in `uses.c`, and a 38-LOC `reads.c` + 63-LOC header split.
- **Move `changes` and `unused` into `check/bodies.c`:** Rejected in skeptical review — `modcache` saves `program->ownership` per module before later modules finish checking, and flushing `unused`/`changes` at `ms_own_begin` would invert `TIER_*` gating and suppress downstream borrow/store/overlap diagnostics.
- **Merge `look_stores.c` (`OwnScopes`) into `borrows.c`:** Rejected in skeptical review — `OwnScopes` tracks lexical block byte ranges, loop scopes, and same-block `Closeable` declaration order that `Borrows` does not track, and `borrows.c` is already 931 LOC under the 1,000-line cap.
