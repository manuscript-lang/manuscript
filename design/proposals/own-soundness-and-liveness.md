# Ownership soundness fixes and liveness-backed borrow checking

* Status: **Approved** (2026-11-30, checked against `99abdd50`; skeptical review **Pass**; owner clarified 2026-11-30 that the 2026-11-25 rule considered global functions, not closures — Option B selected for Stage 2)
* Authors: Antigravity
* Implementation: not yet implemented
* Direction: supersedes the 2026-11-25 no-`move`-on-`fn` rule for closures: a plain `fn(...)` parameter borrows (non-escaping), and a callee that stores or returns a callback writes `move` (owner, 2026-11-30).

## Summary

- Problem: `compiler/own` has soundness holes in indirect closure escapes, capped fixpoints, `if var`/destructuring/`Closeable` look-stores, and byte-offset control-flow approximations in `borrows_judge.c`.
- Change: fix fixpoints and `look_stores.c`, allow `move` on function-typed parameters so signatures govern closure escape, and add an `MsLiveness` point-query hook for `borrows_judge.c`.
- Decision requested: none (Option B approved 2026-11-30).

## Motivation

Verified against `src/compiler/own/` on `99abdd50`:

- **Indirect closure escape** (`escapes.c:109-111, 236-237`): `keeps()` returns `false` for `MS_REF_LOCAL`, `MS_REF_PARAM`, and `MS_REF_NONE`, and `holds()` (`escapes.c:123-126`) checks only named functions/methods. A borrowing closure passed to a function-valued callee that returns or stores it stays `MS_USE_BORROW` and escapes its captured local:

```manuscript
fn identity(f fn() Int) fn() Int {
    return f
}

fn leak_closure(apply fn(fn() Int) fn() Int) fn() Int {
    s := "hello world".clone()
    return apply(() => s.length())
}
```

- **Silent fixpoint truncation** (`escapes.c:536`, `own.c:27`, `taken.c:109`): `ms_own_escapes` caps at 12 rounds and `ms_own_taken` caps at 4 rounds (`taken.c:109` also overwrites `facts->taken[node] = mask` instead of `|=`). Deeper call chains silently stop propagating.
- **Look-store escape holes** (`look_stores.c`):
  - `if var h = outer[0]? { inner := ...; h.view = View(inner) }` links `h -> outer` in `pass->links` and skips `pass->scopes` (`look_stores.c:297-300`), so `judge()` (`look_stores.c:387-388`) sees `scope_of(h) == NULL` and accepts the dangling store.
  - `visit_block` (`look_stores.c:189, 215`) handles only `MS_P_NAME` (missing `[a, b] := ...` and `Type(a) := ...`), and `MS_E_MATCH` (`look_stores.c:330`) records only `arm->bindings.ptr[0]`.
  - `outlives` (`look_stores.c:352`) checks `use->offset > source->end`, missing same-block reverse drop order when a `Closeable` holder is declared before `source` and reads its `&T` field during `close()`.
- **Byte-offset CFG duplication** (`borrows_internal.h:48-73`, `borrows_judge.c:27-78`): `borrows_judge.c` approximates control flow with `Range`, `Exit`, `cut_by_exit`, and `runs_after` instead of sharing the structured backward walk in `own/live*.c`.

Non-goals: no new syntax, no lifetime names, no change to `src/layers.txt` (`tooling`/`lsp` still run `compiler/own` without MIR), and no rewrite of `mir_verify_own.c`.

## Detailed design

### 1. Convergent fixpoints and sound `look_stores.c` (Stage 1)

- **Monotone fixpoints:** Change `taken.c:109` from `facts->taken[node] = mask` to `facts->taken[node] |= mask` (returning `true` only when new bits are set). Replace `round < 4` in `own.c:27` with `while (ms_own_taken(program))` and `round < 12` in `escapes.c:536` with `while (pass.changed)`.
- **Scope tree (`src/compiler/own/scopes.{h,c}`):** Assign each block, `if` arm, `match` arm, and loop body a `scope_id`, `parent_scope`, `loop_scope`, and sequential `decl_index` per binding. Walk all pattern forms (`MS_P_NAME`, `MS_P_LIST`, `MS_P_TYPE`), all `arm->bindings[0..len)`, `for` variables, and `if`-bindings with one shared helper.
- **Transitive alias resolution in `look_stores.c`:** When `note_assign` or `note_call` stores a look into `holder`, follow `pass->links` transitively to every underlying owner (resolving `if var h = outer[0]?` to `outer` and carrying its `holder_param` flag) rather than stopping at `h` when `scope_of(h) == NULL`.
- **Scope + drop-order escape check in `look_stores.c`:** Reject a store of a look viewing `source` into `holder` if:
  1. `holder` is a parameter (`holder_param`) and `source` is a local binding; or
  2. `holder` is read after `source`'s scope exits (or across a loop back-edge containing `source` while `holder` is declared outside that loop) without an intervening unconditional overwrite of `holder`; or
  3. `holder` and `source` share the same scope, `holder` holds a `Closeable` (`ms_check_holds_resource`), and `holder.decl_index < source.decl_index`.

### 2. Signature-governed closure escapes (`move` on `fn` parameters, Stage 2)

- **Signature rule:** A plain `fn(...)` parameter borrows its callback (non-escaping), matching Manuscript's borrow-by-default rule. A function, method, interface operation, or function type that stores, returns, or forwards a callback to a `move` position must declare `move` on that parameter (e.g., `fn identity(move f fn() Int) fn() Int`, `fn(move fn() Int) fn() Int`).
- **Global functions stay friction-free:** A top-level function captures nothing, so it passes to both plain and `move` function parameters without cloning or moving any state.
- **Checker changes:**
  - `taken.c:160, 184`: remove the `MS_TY_FUNCTION` exemption so `move` is accepted on function-typed parameters and bodies that store/return a non-`move` function parameter are diagnosed.
  - `escapes.c`: `keeps()` checks `MS_PARAM_MOVE` on function-typed arguments uniformly for both named and unknown (`MS_REF_LOCAL`, `MS_REF_PARAM`, `MS_REF_NONE`) callees; a closure passed to a `move` position becomes `MS_USE_MOVE` (owning its captures).
  - `src/stdlib/net/router.ms:574-585` stays unchanged and borrowing with zero copies because `middleware[at]` takes a plain (non-`move`) continuation.

### 3. `MsLiveness` query hook for `borrows_judge.c` (Stage 3)

`MsLiveness` (`live.h:29-35`) currently records only whether a binding is live after a use of *itself*. Extend `live.h`, `live_stmt.c`, and `live_expr.c` with an opt-in **point-query table** so `borrows_judge.c` can ask whether `borrow.binding` is live after an arbitrary mutation node `N` without O(nodes * bindings) snapshots:

- **Query API (`live.h`):** Pass an optional sorted array of `(MsNode at, uint32_t binding)` queries into `ms_live_compute_queries(...)`, returning a parallel `bool *live_after` array filled in one backward walk (O(queries) memory, linear in function size for `scaling-check`).
- **Semantic parity with `borrows.c`:** During borrow-query mode in `live_stmt.c`/`live_expr.c`:
  - **`for` iterators (`borrows_internal.h:18, 44`):** Keep the `for` binding live at the end of the loop body so mutating the iterated collection inside the body is still rejected even without a later read of the loop variable.
  - **`if var` writebacks (`borrows.c:805`):** Keep the `if var` binding live at the end of the `if` body so the container stays borrowed until writeback completes.
  - **Uncalled mutating closures (`borrows_judge.c:257-262`) & `change->stored` (`borrows_judge.c:247`):** Pass outer live-set membership into non-escaping closure bodies when answering queries inside `change->lambda`; replace `Change.stored` (byte offset) with the assignment's `MsNode` and answer its query in `walk_assign` (`live_stmt.c:39-59`) after walking the target and before walking `stmt->u.assign.value`.
- **Deletion:** Remove `Range`, `RangeList`, `Exit`, `ExitList`, `cut_by_exit`, `runs_after`, and `body_end` from `borrows_internal.h`, `borrows.c`, and `borrows_judge.c`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/own/taken.c`, `own.c`, `escapes.c` | `|=` in `taken.c:109`; unbounded fixpoints; allow/enforce `move` on `fn` params | deep call-chain test (>12 hops); `leak_closure` reject test; `move fn` accept test |
| `src/compiler/own/scopes.{h,c}`, `look_stores.c` | lexical scope tree, unified pattern walk, transitive `if var` link resolution, `Closeable` drop-order check | reject tests for `if var` alias, destructuring, `match` multi-binding, `Closeable` look |
| `src/compiler/own/live.h`, `live_stmt.c`, `live_expr.c` | optional `(node, binding)` point-query table + `for`/`if var`/closure parity | `ctest`, `conform`, `scaling-check` |
| `src/compiler/own/borrows*.{h,c}` | replace `Range`/`Exit`/`runs_after` with `MsLiveness` point queries | full `conform`, `ownership-fuzz`, `scaling-check` |
| `src/stdlib/`, `documentation/`, `design/wiki/` | add `move` to stdlib functions that store/return callback params; update `references.md` and wiki | `conform`, `docs-check`, `repo-check` |

## Compatibility

- Stages 1 and 3 reject only unsound programs (silent dangling views/UAFs) and preserve all valid stdlib and conformance fixtures.
- Stage 2 requires `move` on function-typed parameters whose bodies store or return the callback (e.g., `promise`, combinators storing callbacks); synchronous callbacks such as `src/stdlib/net/router.ms:574-585` stay unchanged.

## Alternatives considered

- **Do nothing:** leaves `leak_closure` UAF, silent fixpoint truncation, `if var`/destructuring/`Closeable` look-store bypasses, and duplicated byte-offset CFG logic.
- **Conservative unknown callees without `move` on `fn`:** breaks `src/stdlib/net/router.ms:574-585` and synchronous higher-order callbacks.
- **Move borrow/look checks to `compiler/mir`:** violates `src/layers.txt` (`tooling`/`lsp` do not lower to MIR) and delays diagnostics past `ms check`.

## Stages

1. Monotone fixpoints (`taken.c`, `own.c`, `escapes.c`) + `own/scopes.{h,c}` and `look_stores.c` soundness fixes (`ctest`, `lint`, `conform`, `ownership-fuzz`).
2. Allow and enforce `move` on function-typed parameters + update stdlib/docs/wiki (`ctest`, `lint`, `conform`, `docs-check`).
3. `MsLiveness` point-query hook + delete `Range`/`Exit`/`runs_after` in `borrows*.c` (`ctest`, `lint`, `conform`, `scaling-check`, `ownership-fuzz`).
